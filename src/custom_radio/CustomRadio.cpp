// CustomRadio.cpp — First-party VISE ABI 1.6+ plugin for GTA VI 1.0.2.1 (Wishlist #23, v3.3.1)
//
// Seamless, real-time-safe multi-station custom radio song injector for GTA VI (1.0.2.1):
//   - Drop audio files (.mp3, .wav, .flac, .m4a, .aac, .wma, .ogg, .opus) into per-station
//     folders under <InstallRoot>\vise-mods\custom-radio\stations\<station_slug>\ (survives
//     VODKA bin\ upgrades!) across all 24 GTA VI stations, plus optional stations\custom\
//     (automatically disabled when empty).
//   - Auto-parses "Artist - Title.ext" from filenames with optional per-station tracks.ini
//     overrides (artist, title, gain_db, weight, slot, enabled).
//   - Binary-verified 1.0.2.1 hooks (5 VISE ABI 1.6+ hooks + VISE::_SET_TEXT_LABEL native API,
//     zero DX12 hooks, zero overlay, zero collision with VISE's built-in CText::FindEntry hook):
//       1. audWavePlayer::GenerateFrame          (RVA 0x00034EB0, VT_WAVE_PLAYER 0x065F4E20 slot 0)
//          Lock-free 4-station broadcast pool (`kMaxActiveStreams = 4`) + Sample-0 Pre-Ducking
//          (`MultiStationPreDuckTable`). Each active station has its own `MixFramePacer` keyed on
//          `[g_AudioMixer+0x1548]` (`0x0A924088`) and sticky `primary_wp_`, silencing concurrent
//          overlapping wave players (crossfades, DJ speech, stems) while feeding ALL emitters
//          tuned to that station (player car, NPC cars, boomboxes, world speakers, player earbuds)
//          with exact sample-synced 48 kHz PCM and preserving GTA VI's native 3D spatialization,
//          cabin/door muffling, distance rolloff, Doppler shift, radio volume, and pause/cutscene/
//          dialogue ducking. ZERO locks, ZERO heap allocs, ZERO file I/O, ZERO VirtualQuery.
//       2. FindEntityRadioSongText               (RVA 0x04C0BBD0)
//       3. FindEntityRadioArtistText             (RVA 0x04C0BD00)
//          Resolves the queried entity's tuned station immediately on Frame 0 via GTA VI's own
//          GetEntityRadioStation (0x04C08790, matching both ECS emitter & radio slot paths)
//          against the lock-free pre-published per-station `StationHudPool` (64 exclusively
//          leased verified global PRD0 label pairs via VISE::_SET_TEXT_LABEL with live 24-station
//          vanilla collision eviction), giving ZERO frames of vanilla song-name flicker on station
//          tune, Radio Wheel hover, car entry, or post-repair reload while leaving vanilla
//          stations 100% untouched.
//       4. TrackType1::ApplyTransitionMixParams  (RVA 0x00E0F930, VT_TrackType1 0x061DA120 +0xA8)
//          Matches ANY active custom station pool slot AND arms Sample-0 pre-ducking directly on
//          the audio thread (0.0 ms latency) whenever a streaming TrackType1 belongs to a station
//          whose live BroadcastClock is on a custom song — eliminating split-second vanilla audio
//          bleed on station switches, car entry/re-entry, and gas station repairs!
//       5. TrackType3::GetDuckingDb              (RVA 0x00B18800, called from TrackType1::ApplyMix)
//          Returns 0.0 dB for ANY active custom station sound_id across all world emitters so
//          underlying vanilla DJ talkover never dips custom songs mid-playback.
//   - Universal world radio sync: enumerates ALL 24 GTA VI stations directly from
//     `g_RadioAudioEntity` (`0x0AB5CDF8`: `[+0x840]` count, `[+0x040 + i*8]` `audRadioStation*`,
//     `[station+0x61C] != -1` active stream slot, `[station+0x650]` mute flag) plus player car,
//     earbuds, and outside running vehicle speakers under `g_AudioScriptLock`.
//   - Warm stream retention (`kWarmRetainMs = 4500 ms`): keeps recently audible streams warm in
//     RAM across gas station repairs, brief car exits, retunes, and short fades for instant 0 ms
//     or zero-bleed seek resume.
//   - 100% untouched pass-through when empty. Zero default hotkeys (`ToggleKey=NONE`), zero
//     network calls, zero save writes, clean quiesced shutdown & Media Foundation teardown.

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
#include <random>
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
constexpr const char* kPluginVersion = "3.3.1";
constexpr const char* kPluginAuthor  = "gta6-mods";

// Verified GTA VI 1.0.2.1 (game_scarlett_master.exe) PE identity.
constexpr uint32_t kExpectedCoffTimestamp = 0x6AF783D4u;
constexpr uint64_t kExpectedImageSize     = 184995840ull; // 0x0B06D000
constexpr uint64_t kMaxExpectedImageSize  = kExpectedImageSize + (16ull << 20); // allow native-PC appended sections (.pcdata/.pctext)

// Verified hook RVAs (1.0.2.1).
constexpr uint64_t kRvaWavePlayerGenerate        = 0x00034EB0ull; // uint8_t(void* wavePlayer)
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
constexpr uint64_t kRvaGetPlayerRadioSlot     = 0x04FD4560ull; // void*(void* radioAudioEntity)
constexpr uint64_t kRvaResolveEntityHandle    = 0x00350170ull; // CEntity*(const NativeHandle* handle)
constexpr uint64_t kRvaGetEntityRadioSlot     = 0x01BE5130ull; // audRadioSlot*(CEntity* entity)
constexpr uint64_t kRvaGetEntityRadioStation  = 0x04C08790ull; // void(uint32_t* outHash, const NativeHandle* entity) — exact 2-branch ECS+slot match with FindEntityRadioSongText
constexpr uint64_t kRvaGetCurrentTrack        = 0x05103000ull; // jmp -> 0x05103030: void*(void* radioStation)
constexpr uint64_t kRvaGetCurrentTrackBody  = 0x05103030ull;
constexpr uint64_t kRvaGetTrackTextId       = 0x02462C30ull; // uint32_t(void* radioTrack)
constexpr uint64_t kRvaAudioLock            = 0x00004B40ull; // void(void* csToken)
constexpr uint64_t kRvaAudioUnlock          = 0x04D9DAB0ull; // void(void* csToken)
constexpr uint64_t kRvaGetStationByIndex    = 0x05335960ull; // proves [g_RadioAudioEntity+0x840] count & [+0x040+i*8] array
constexpr uint64_t kRvaGetStationIndexByH   = 0x055ABF30ull; // proves [station+0x360]->[+0x08] hash lookup
constexpr uint64_t kRvaIsStreamSlotActive   = 0x04DA2930ull; // proves [station+0x61C] != -1 streaming check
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

constexpr size_t kOffRadioEntityStations = 0x0040u; // audRadioStation* m_Stations[i] (verified at 0x05335960)
constexpr size_t kOffRadioEntityNumSt    = 0x0840u; // uint32_t m_NumStations (verified at 0x05335960 / 0x055ABF30)
constexpr size_t kOffSlotStationPtr      = 0x01C0u; // audRadioStation* tuned station on radio slot
constexpr size_t kOffSlotRadioIsOn       = 0x03D7u; // uint8_t radio power state on radio slot
constexpr size_t kOffStationMetaPtr      = 0x0360u; // station metadata object -> [+0x08] = uint32_t stationHash
constexpr size_t kOffStationStreamSlot   = 0x061Cu; // int32_t m_StreamSlotIndex (-1 = not streaming; != -1 = audible)
constexpr size_t kOffStationMutedFlag    = 0x0650u; // uint8_t m_IsMuted (1 = muted/paused)
constexpr size_t kOffMetaNameHash        = 0x0008u; // uint32_t JOAAT hash in audio metadata object
constexpr size_t kOffTrackSyncPtr        = 0x0078u; // TrackType1/inner sync object -> [+0x00]=audRadioStation*, [+0x08]=uint16_t soundId
constexpr size_t kOffTrack3OuterSyncPtr  = 0x0088u; // TrackType3 outer (+0x10 inner + 0x78) -> sync object
constexpr size_t kOffTrackSyncStationPtr = 0x0000u; // audRadioStation* back-pointer on sync object (verified at 0x00126FF8)
constexpr size_t kOffTrackSyncSoundId    = 0x0008u; // uint16_t soundId matching WP_SOUND_ID
constexpr size_t kOffTrack1MixVolDb      = 0x0210u; // TrackType1 cached RadioTrackMixParams.volume_db (+0x110 + 0x100)
constexpr size_t kOffTrackSoundMetaPtr   = 0x02F8u; // track sound metadata object -> [+0x08] = uint32_t trackSoundHash

// Exact prologues verified against 1.0.2.1 game_scarlett_master.exe.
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
constexpr std::array<uint8_t, 16> kSigTrack1ApplyMix = {
    0xC5, 0xFC, 0x10, 0x02, 0xC5, 0xFC, 0x10, 0x4A,
    0x20, 0xC5, 0xFC, 0x11, 0x89, 0x30, 0x01, 0x00
};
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
constexpr std::array<uint8_t, 16> kSigGetEntityRadioStation = {
    0x56, 0x57, 0x48, 0x83, 0xEC, 0x58, 0x48, 0x89,
    0xCE, 0x48, 0x8B, 0x02, 0x48, 0x8B, 0x4A, 0x08
};
constexpr std::array<uint8_t, 5> kSigGetCurrentTrackTramp = {
    0xE9, 0x2B, 0x00, 0x00, 0x00
};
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
// Unpatched body of sysCriticalSectionToken::Lock at 0x4B40 + 0x10 (verified against 1.0.2.1):
// On Tequila Native (LARP_TTAS_SPINFIX), tequila_pc::engine::spins can detour bytes 0..13 of 0x4B40
// before CustomRadio initializes; we ONLY call 0x4B40 (never hook it), so verifying a valid
// detour opcode at +0x00 paired with the exact 32-byte body at +0x10 stays 100% fail-closed.
constexpr uint64_t kRvaAudioLockBody = kRvaAudioLock + 0x10ull;
constexpr std::array<uint8_t, 32> kSigAudioLockBody = {
    0x8B, 0x19, 0x65, 0x48, 0x8B, 0x04, 0x25, 0x58,
    0x00, 0x00, 0x00, 0x48, 0x89, 0xCE, 0x48, 0x8B,
    0x00, 0x8B, 0xB8, 0x54, 0x14, 0x00, 0x00, 0x83,
    0xFF, 0xFF, 0x0F, 0x84, 0x83, 0x00, 0x00, 0x00
};
constexpr std::array<uint8_t, 16> kSigAudioUnlock = {
    0x48, 0x8B, 0x01, 0xFF, 0x49, 0x10, 0x75, 0x2A,
    0x49, 0xB8, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF
};
constexpr std::array<uint8_t, 16> kSigGetStationByIndex = {
    0x39, 0x91, 0x40, 0x08, 0x00, 0x00, 0x76, 0x08,
    0x89, 0xD0, 0x48, 0x8B, 0x44, 0xC1, 0x40, 0xC3
};
constexpr std::array<uint8_t, 16> kSigGetStationIndexByHash = {
    0x4C, 0x63, 0x81, 0x40, 0x08, 0x00, 0x00, 0xB8,
    0xFF, 0xFF, 0xFF, 0xFF, 0x4D, 0x85, 0xC0, 0x7E
};
constexpr std::array<uint8_t, 7> kSigIsStreamSlotActive = {
    0x83, 0xF9, 0xFF, 0x0F, 0x95, 0xC0, 0xC3
};
constexpr std::array<uint8_t, 13> kSigGenerateFrameReadMix = {
    0x48, 0x8B, 0x05, 0x11, 0xE8, 0x8E, 0x0A,
    0x8B, 0x90, 0x48, 0x15, 0x00, 0x00
};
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
constexpr uint64_t kNatGetEntityRadioIsOn       = 0x2D6C7D8A73506B74ull; // (h,b)->b
constexpr uint64_t kNatIsRadioRetuning          = 0xB5DEB19A5EAE58C6ull; // ()->b
constexpr uint64_t kNatSkipRadioForward         = 0x71D163DA92244226ull; // ()->void
constexpr uint64_t kNatGetPauseStateFlags       = 0x720E1FEEB8C2F549ull; // ()->i32

using WavePlayerGenerateFn   = uint8_t(__fastcall*)(void* wp);
using FindEntityRadioTextFn  = uint32_t(__fastcall*)(const void* entity_handle_pair);
using RadioTrackApplyMixFn   = void(__fastcall*)(void* radio_track, const RadioTrackMixParams* mix_params);
using Track3GetDuckingDbFn   = float(__fastcall*)(void* track3_outer);
using GetPlayerRadioSlotFn    = void*(__fastcall*)(void* radio_entity);
using ResolveEntityHandleFn   = void*(__fastcall*)(const vise::NativeHandle* handle);
using GetEntityRadioSlotFn    = void*(__fastcall*)(void* entity);
using GetEntityRadioStationFn = void(__fastcall*)(uint32_t* out_station_hash, const vise::NativeHandle* handle);
using GetCurrentTrackFn       = void*(__fastcall*)(void* radio_station);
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
std::atomic<bool>     g_audio_suppressed{false}; // true during cutscene, loading, player switch, pause, or not playing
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

uint64_t g_nat_set_text_label   = 0u;
uint64_t g_nat_clear_text_label = 0u;

GetPlayerRadioSlotFn    g_get_player_radio_slot    = nullptr;
ResolveEntityHandleFn   g_resolve_entity_handle    = nullptr;
GetEntityRadioSlotFn    g_get_entity_radio_slot    = nullptr;
GetEntityRadioStationFn g_get_entity_radio_station = nullptr;
GetCurrentTrackFn       g_get_current_track        = nullptr;
GetTrackTextIdFn      g_get_track_text_id     = nullptr;
AudioLockFn           g_audio_lock            = nullptr;
AudioUnlockFn         g_audio_unlock          = nullptr;

uint64_t g_image_base = 0;
uint64_t g_image_size = 0;

// ---- Configuration ----------------------------------------------------------------------------

enum class MixMode : int {
    Weighted     = 0,
    Proportional = 1,
    Replace      = 2,
};

struct Config {
    std::atomic<bool>  enabled{true};
    std::atomic<int>   toggle_vk{0};
    std::atomic<int>   reload_vk{0};
    std::atomic<int>   next_track_vk{0};
    std::atomic<int>   mix_mode{static_cast<int>(MixMode::Proportional)};
    std::atomic<float> custom_track_chance{0.50f};
    std::atomic<int>   vanilla_track_estimate{0};
    std::atomic<bool>  shuffle{true};
    std::atomic<float> master_gain_db{-3.0f};
    std::atomic<bool>  compensate_headroom{true};
    std::atomic<int>   fade_ms{25};
    std::atomic<bool>  replace_dj_chatter{false};
    std::atomic<bool>  advance_vanilla_on_end{false};
    std::atomic<bool>  hud_text_override{true};
    std::atomic<bool>  debug_log{false};
    std::wstring       root_dir_override;
    std::string        custom_station_host{"the_vault_radio"};
};

Config g_cfg{};

// ---- Lock-free Per-Station HUD & Pre-Duck Registry --------------------------------------------

StationHudPool        g_hud_pool{};
std::atomic<uint64_t> g_player_ped_lo{0u};
std::atomic<uint64_t> g_player_ped_hi{0u};
std::atomic<uint64_t> g_player_veh_lo{0u};
std::atomic<uint64_t> g_player_veh_hi{0u};
std::atomic<uint64_t> g_prev_veh_lo{0u};
std::atomic<uint64_t> g_prev_veh_hi{0u};

// ---- Shared Real-Time Multi-Station Audio Pool (script thread publishes -> audio thread reads) -

enum class StreamSlotState : uint8_t {
    Inactive     = 0u,
    PreDuckOnly  = 1u, // Opening/seeking or warm-retained: sample-0 silence on sound_id
    ActiveCustom = 2u, // Mixing custom PCM via MixFramePacer
};

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324)
#endif
struct alignas(64) StreamAudioSlot {
    std::atomic<uint8_t>  state{0u};
    std::atomic<uint8_t>  preduck_from_zero{1u};
    std::atomic<uint16_t> sound_id{0xFFFFu};
    std::atomic<uint32_t> station_hash{0u};
    std::atomic<uint64_t> active_gen{0u};
    std::atomic<float>    track_gain_db{0.0f};
};
#ifdef _MSC_VER
#pragma warning(pop)
#endif

MultiAudioStreamer<kMaxActiveStreams>          g_streamer{};
std::array<StreamAudioSlot, kMaxActiveStreams> g_audio_slots{};
MultiStationPreDuckTable                       g_preduck_table{};

// Audio-thread-only per-slot pacers (NEVER touched from script thread while hooks are active).
std::array<MixFramePacer, kMaxActiveStreams>   g_pacers{};

// Observable diagnostics counters (atomic relaxed).
std::atomic<uint64_t> g_mixer_frames_injected{0u};
std::atomic<uint64_t> g_mixer_secondary_muted{0u};
std::atomic<uint64_t> g_mixer_wp_handoffs{0u};
std::atomic<uint64_t> g_preduck_arms{0u};
std::atomic<uint64_t> g_preduck_blocks_silenced{0u};
std::atomic<uint64_t> g_hud_overrides_served{0u};
std::atomic<uint64_t> g_mix_overrides_applied{0u};
std::atomic<uint64_t> g_dj_ducks_blocked{0u};
std::atomic<uint64_t> g_sound_id_handoffs{0u};
std::atomic<uint64_t> g_live_seeks_performed{0u};
std::atomic<uint64_t> g_warm_resumes{0u};
std::atomic<uint64_t> g_world_streams_started{0u};
std::atomic<float>    g_debug_last_headroom_db{0.0f};

// ---- Script-thread-only radio library, broadcast clocks & multi-slot control state ------------

constexpr uint64_t kSoundIdGraceMs        = 2500u; // Grace across vanilla track-to-track gaps
constexpr uint64_t kWarmRetainMs          = 4500u; // Keep stream warm across gas-station repairs / brief exits / retunes
constexpr uint64_t kWarmInstantDriftMs    = kWarmRetainMs; // Full warm-retention window via O(1) buffer skip or in-place seek
constexpr uint64_t kWorldAttachDebounceMs = 250u;  // Debounce passing NPC traffic flickering at audible range edge
constexpr uint64_t kWorldReopenCooldownMs = 8000u; // Cooldown between cold reopens on the same non-player world station

struct StationBank {
    std::string             slug;
    std::string             display_name;
    uint32_t                primary_hash           = 0u;
    uint32_t                secondary_hash         = 0u;
    uint32_t                vanilla_track_count    = 0u;
    bool                    is_custom_only         = false;
    bool                    last_observed_is_music = false;
    bool                    last_observed_muted    = false;
    bool                    was_audible_vanilla    = false;
    uint32_t                last_track_sound_hash  = 0u;
    uint32_t                last_track_text_id     = 0u;
    uint64_t                world_audible_since_ms = 0u;
    uint64_t                last_world_release_ms  = 0u;
    std::vector<TrackEntry> tracks;
    PlaylistSelector        selector;
    StationBroadcastClock   clock;
};

struct StreamControlSlot {
    bool     allocated                  = false;
    bool     is_warm_retained           = false;
    bool     is_player_priority         = false;
    bool     pending_next_custom        = false;
    uint32_t station_hash               = 0u;
    size_t   bank_idx                   = static_cast<size_t>(-1);
    size_t   track_idx                  = static_cast<size_t>(-1);
    uint64_t playing_gen                = 0u;
    uint64_t warm_since_ms              = 0u;
    uint64_t warm_clock_ms              = 0u;
    uint64_t last_audible_ms            = 0u;
    uint64_t sound_id_missing_since_ms  = 0u;
};

struct DurationProbeResult {
    uint64_t epoch       = 0u;
    size_t   bank_idx    = 0u;
    size_t   track_idx   = 0u;
    uint64_t duration_ms = 0u;
};

struct WorldStationSnapshot {
    size_t   bank_idx         = static_cast<size_t>(-1);
    uint32_t station_hash     = 0u;
    uint32_t track_sound_hash = 0u;
    uint32_t track_text_id    = 0u;
    uint16_t sound_id         = 0xFFFFu;
    int32_t  stream_slot_idx  = -1;
    uint8_t  muted_byte       = 0u;
    bool     has_track        = false;
    bool     is_audible       = false;
    bool     is_player_slot   = false;
    bool     from_outside_veh = false;
    float    track_mix_vol_db = 0.0f;
};

std::vector<StationBank>              g_station_banks;
std::unordered_map<uint32_t, size_t>  g_hash_to_bank;
size_t                                g_total_custom_tracks = 0;
uint64_t                              g_library_epoch       = 0u;
std::wstring                          g_resolved_root_dir;

std::array<StreamControlSlot, kMaxActiveStreams> g_ctrl_slots{};
std::array<uint32_t, kMaxStationHudSlots>        g_active_vanilla_song_hashes{};
size_t                                           g_active_vanilla_song_count = 0u;

std::mutex                       g_dur_mutex;
std::vector<DurationProbeResult> g_pending_durations;

uint64_t g_next_gen                  = 1u;
uint64_t g_last_player_ped_lo        = 0u;
uint64_t g_last_player_ped_hi        = 0u;
vise::NativeHandle g_last_player_veh{};
bool     g_attached_outside_veh      = false;
uint32_t g_player_station_hash       = 0u;
uint64_t g_radio_clock_ms            = 0u;
uint64_t g_last_clock_wall_ms        = 0u;
uint64_t g_last_bg_clock_sync_ms     = 0u;
bool     g_clocks_preseeded          = false;
bool     g_was_audio_suppressed      = false;
uint64_t g_custom_tracks_started     = 0u;
uint64_t g_last_summary_ms           = 0u;
uint64_t g_last_sum_frames           = 0u;
uint64_t g_last_sum_muted            = 0u;
uint64_t g_last_sum_wp_handoffs      = 0u;
uint64_t g_last_sum_preduck_arms     = 0u;
uint64_t g_last_sum_preduck_blocks   = 0u;
uint64_t g_last_sum_hud              = 0u;
uint64_t g_last_sum_mix_overrides    = 0u;
uint64_t g_last_sum_dj_ducks         = 0u;
uint64_t g_last_sum_seeks            = 0u;
uint64_t g_last_sum_warm_resumes     = 0u;
uint64_t g_last_sum_world_streams    = 0u;
uint64_t g_last_sum_tracks           = 0u;
uint64_t g_last_poll_ms              = 0u;
uint64_t g_last_key_poll_ms          = 0u;
bool     g_toggle_was_down           = false;
bool     g_reload_was_down           = false;
bool     g_next_was_down             = false;
bool     g_was_loading               = false;
bool     g_loading_reset_done        = false;
uint64_t g_loading_settle_until_ms   = 0u;
constexpr uint64_t kPostLoadingSettleMs = 500u;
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
// Init-only VirtualQuery check (NEVER call on runtime ticks or hooks).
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
        log_line(VISE_LOG_WARN, true,
                 "signature mismatch at %s (0x%llX, got %02X %02X %02X %02X %02X %02X) — staying inert",
                 label, rva,
                 N > 0 ? actual[0] : 0u, N > 1 ? actual[1] : 0u, N > 2 ? actual[2] : 0u,
                 N > 3 ? actual[3] : 0u, N > 4 ? actual[4] : 0u, N > 5 ? actual[5] : 0u);
        return false;
    }
    return true;
}

bool verify_audio_lock_signature()
{
    if (kRvaAudioLock >= g_image_size || (g_image_size - kRvaAudioLock) < (0x10u + kSigAudioLockBody.size())) {
        log_line(VISE_LOG_WARN, true, "signature AudioScriptLock (0x%llX) out of image range — staying inert", kRvaAudioLock);
        return false;
    }
    const uint64_t addr = g_image_base + kRvaAudioLock;
    if (!is_readable_range(addr, 0x10u + kSigAudioLockBody.size())) {
        log_line(VISE_LOG_WARN, true, "signature AudioScriptLock (0x%llX) unreadable — staying inert", kRvaAudioLock);
        return false;
    }
    const auto* actual = reinterpret_cast<const uint8_t*>(addr);
    if (std::memcmp(actual, kSigAudioLock.data(), kSigAudioLock.size()) == 0) {
        return true;
    }
    // Accept a runner-installed detour at 0x4B40 (e.g. Tequila Native LARP_TTAS_SPINFIX) ONLY when
    // byte 0..1 is an x64 unconditional jump/trampoline AND bytes +0x10..+0x2F match 1.0.2.1 verbatim.
    const bool is_detour =
        actual[0] == 0xE9u ||
        (actual[0] == 0xFFu && actual[1] == 0x25u) ||
        (actual[0] == 0x48u && actual[1] == 0xB8u) ||
        (actual[0] == 0x49u && actual[1] == 0xBBu);
    const bool body_ok = (std::memcmp(actual + 0x10u, kSigAudioLockBody.data(), kSigAudioLockBody.size()) == 0);
    if (is_detour && body_ok) {
        log_line(VISE_LOG_INFO, false,
                 "AudioScriptLock (0x%llX) has runner detour (%02X %02X) with verified 1.0.2.1 body — calling through detour",
                 kRvaAudioLock, actual[0], actual[1]);
        return true;
    }
    log_line(VISE_LOG_WARN, true,
             "signature mismatch at AudioScriptLock (0x%llX, got %02X %02X %02X %02X %02X %02X, body_ok=%d) — staying inert",
             kRvaAudioLock, actual[0], actual[1], actual[2], actual[3], actual[4], actual[5], body_ok ? 1 : 0);
    return false;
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
    const uint64_t expect_rt_update = g_image_base + kRvaTrack1Update;
    const uint64_t expect_rt_time   = g_image_base + kRvaTrack1GetTime;
    const uint64_t expect_rt_mix    = g_image_base + kRvaTrack1ApplyMix;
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
            g_cfg.vanilla_track_estimate.store(parse_int_clamped(val, 0, 0, 200), std::memory_order_relaxed);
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
             "config loaded: enabled=%d mix_mode=%d chance=%.2f vanilla_est=%d shuffle=%d gain=%.1fdB comp_headroom=%d fade=%dms hud=%d custom_host=%s toggle_vk=0x%02X debug=%d",
             g_cfg.enabled.load() ? 1 : 0,
             g_cfg.mix_mode.load(),
             g_cfg.custom_track_chance.load(),
             g_cfg.vanilla_track_estimate.load(),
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
            candidate = plugin_dir + L"..\\" + ov;
        }
    } else {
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
    g_hud_pool.reset_all();
    g_total_custom_tracks = 0;
    g_clocks_preseeded    = false;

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

    auto make_runtime_entropy_seed = []() noexcept -> uint64_t {
        uint64_t s = GetTickCount64();
        LARGE_INTEGER qpc{};
        QueryPerformanceCounter(&qpc);
        s = splitmix64(s ^ static_cast<uint64_t>(qpc.QuadPart));
        s = splitmix64(s ^ (static_cast<uint64_t>(GetCurrentProcessId()) << 32) ^
                       static_cast<uint64_t>(GetCurrentThreadId()));
        try {
            std::random_device rd;
            const uint64_t r = (static_cast<uint64_t>(rd()) << 32) ^ static_cast<uint64_t>(rd());
            s = splitmix64(s ^ r);
        } catch (...) {
        }
        return s ? s : 0x517CC1B727220A95ull;
    };
    const uint64_t seed_base = make_runtime_entropy_seed();
    g_mix_rng = PlaylistSelector(splitmix64(seed_base ^ 0xA5A5F0F012345678ull));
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
        if (g_station_banks.size() >= kMaxStationHudSlots) {
            log_line(VISE_LOG_WARN, false, "station bank limit (%zu) reached; skipping '%s'",
                     kMaxStationHudSlots, folder_u8.c_str());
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
        bank.primary_hash        = hashes[0];
        bank.secondary_hash      = (hashes.size() > 1u) ? hashes[1] : 0u;
        bank.vanilla_track_count = st_def ? st_def->vanilla_track_count : 0u;
        bank.is_custom_only      = false;
        bank.tracks              = std::move(tracks);
        bank.selector            = PlaylistSelector(splitmix64(seed_base ^ (static_cast<uint64_t>(hashes[0]) << 17)));
        bank.selector.reset(bank.tracks.size());

        g_total_custom_tracks += bank.tracks.size();
        for (uint32_t h : hashes) {
            g_hash_to_bank[h] = bank_idx;
        }
        g_hud_pool.configure_station(bank_idx, bank.primary_hash, bank.secondary_hash);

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
            const auto existing_it = g_hash_to_bank.find(host_hashes[0]);
            size_t bank_idx = static_cast<size_t>(-1);
            bool replaced_existing = false;
            if (existing_it != g_hash_to_bank.end() && existing_it->second < g_station_banks.size()) {
                bank_idx = existing_it->second;
                replaced_existing = true;
                g_total_custom_tracks -= g_station_banks[bank_idx].tracks.size();
            } else if (g_station_banks.size() < kMaxStationHudSlots) {
                bank_idx = g_station_banks.size();
            }

            if (bank_idx < kMaxStationHudSlots) {
                StationBank bank{};
                bank.slug           = "custom";
                bank.display_name   = "Custom Radio";
                bank.primary_hash   = host_hashes[0];
                bank.secondary_hash = (host_hashes.size() > 1u) ? host_hashes[1] : 0u;
                bank.is_custom_only = true;
                bank.tracks         = std::move(custom_station_tracks);
                bank.selector       = PlaylistSelector(seed_base ^ 0xC0570423ull);
                bank.selector.reset(bank.tracks.size());

                g_total_custom_tracks += bank.tracks.size();
                for (uint32_t h : host_hashes) {
                    g_hash_to_bank[h] = bank_idx;
                }
                g_hud_pool.configure_station(bank_idx, bank.primary_hash, bank.secondary_hash);
                log_line(VISE_LOG_INFO, true,
                         "loaded stations/custom/ (%zu track(s), 100%% custom-only on host '%s' 0x%08X%s)",
                         bank.tracks.size(), host_slug.c_str(), host_hashes[0],
                         replaced_existing ? ", overriding host folder" : "");
                if (replaced_existing) {
                    g_station_banks[bank_idx] = std::move(bank);
                } else {
                    g_station_banks.push_back(std::move(bank));
                }
            }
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
    std::vector<MultiAudioStreamer<kMaxActiveStreams>::DurationProbeJob> jobs;
    jobs.reserve(g_total_custom_tracks);
    for (size_t b = 0u; b < g_station_banks.size(); ++b) {
        const auto& tracks = g_station_banks[b].tracks;
        for (size_t t = 0u; t < tracks.size(); ++t) {
            if (tracks[t].duration_ms == 0u && !tracks[t].failed) {
                jobs.push_back({epoch, b, t, tracks[t].full_path});
            }
        }
    }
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
        bank.last_observed_is_music = false;
        bank.last_observed_muted    = false;
        bank.was_audible_vanilla    = false;
        bank.last_track_sound_hash  = 0u;
        bank.last_track_text_id     = 0u;
        bank.world_audible_since_ms = 0u;
        bank.last_world_release_ms  = 0u;
    }
    g_clocks_preseeded = false;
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

// ---- VISE text label helpers (script thread only) ---------------------------------------------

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

void clear_all_hud_labels(bool allow_natives)
{
    g_hud_pool.clear_all([allow_natives](uint32_t h) {
        if (allow_natives) clear_vise_text_label(h);
    });
}

// ---- Station mix policy & multi-slot stream management (script thread only) -------------------

bool is_always_custom_station(const StationBank& bank)
{
    const auto mode = static_cast<MixMode>(g_cfg.mix_mode.load(std::memory_order_relaxed));
    return bank.is_custom_only || mode == MixMode::Replace;
}

bool should_inject_custom_track(const StationBank& bank)
{
    size_t healthy_count = 0u;
    for (const auto& t : bank.tracks) {
        if (!t.failed) ++healthy_count;
    }
    if (healthy_count == 0u) return false;
    if (is_always_custom_station(bank)) return true;

    const auto mode = static_cast<MixMode>(g_cfg.mix_mode.load(std::memory_order_relaxed));
    double prob = 0.5;
    if (mode == MixMode::Proportional) {
        prob = compute_proportional_custom_prob(
            healthy_count,
            bank.vanilla_track_count,
            g_cfg.vanilla_track_estimate.load(std::memory_order_relaxed));
    } else {
        prob = static_cast<double>(std::clamp(g_cfg.custom_track_chance.load(std::memory_order_relaxed), 0.0f, 1.0f));
    }
    if (prob <= 0.0) return false;
    if (prob >= 1.0) return true;
    return g_mix_rng.next_unit_double() < prob;
}

size_t find_slot_by_bank(size_t bank_idx) noexcept
{
    for (size_t s = 0; s < kMaxActiveStreams; ++s) {
        if (g_ctrl_slots[s].allocated && g_ctrl_slots[s].bank_idx == bank_idx) {
            return s;
        }
    }
    return kMaxActiveStreams;
}

bool is_bank_actively_streaming(size_t bank_idx) noexcept
{
    const size_t s = find_slot_by_bank(bank_idx);
    return s < kMaxActiveStreams && !g_ctrl_slots[s].is_warm_retained;
}

bool has_any_allocated_slot() noexcept
{
    for (size_t s = 0; s < kMaxActiveStreams; ++s) {
        if (g_ctrl_slots[s].allocated) return true;
    }
    return false;
}

void publish_bank_hud_state(size_t bank_idx)
{
    if (bank_idx >= g_station_banks.size()) return;
    const StationBank& bank = g_station_banks[bank_idx];
    const BroadcastState& bs = bank.clock.state();

    if (!g_cfg.enabled.load(std::memory_order_relaxed) || !bs.initialized || !bs.active_is_custom ||
        bs.active_track_idx >= bank.tracks.size()) {
        g_hud_pool.set_station_vanilla(bank_idx, [](uint32_t h) { clear_vise_text_label(h); });
        g_preduck_table.disarm_station(bank.primary_hash);
        if (bank.secondary_hash != 0u) g_preduck_table.disarm_station(bank.secondary_hash);
        return;
    }

    const TrackEntry& tr = bank.tracks[bs.active_track_idx];
    const bool replace_dj     = g_cfg.replace_dj_chatter.load(std::memory_order_relaxed);
    const size_t slot_idx     = find_slot_by_bank(bank_idx);
    const bool slot_active    = (slot_idx < kMaxActiveStreams) && !g_ctrl_slots[slot_idx].is_warm_retained;
    const bool slot_warm      = (slot_idx < kMaxActiveStreams) && g_ctrl_slots[slot_idx].is_warm_retained;
    const bool slot_is_player = (slot_idx < kMaxActiveStreams) && g_ctrl_slots[slot_idx].is_player_priority;
    const bool suppressed     = g_audio_suppressed.load(std::memory_order_relaxed);

    // Clear stale custom HUD + preduck whenever the station is playing vanilla audio or in DJ chatter
    // without an active custom stream (prevents wrong-title HUD flashes when tuning in during DJ talk).
    if (!slot_active &&
        (bank.was_audible_vanilla || (!bank.is_custom_only && !replace_dj && !bank.last_observed_is_music))) {
        g_hud_pool.set_station_vanilla(bank_idx, [](uint32_t h) { clear_vise_text_label(h); });
        g_preduck_table.disarm_station(bank.primary_hash);
        if (bank.secondary_hash != 0u) g_preduck_table.disarm_station(bank.secondary_hash);
        return;
    }

    const bool force_override = slot_active || bank.is_custom_only || replace_dj;
    // Strict narrow preduck eligibility: ONLY when unpaused/uncutscene/unmuted AND the station
    // actually owns an active playing custom track (or a warm-retained player track ready to resume).
    // Inactive background stations NEVER stay preduck_eligible.
    const bool preduck_elig = !suppressed && !bank.last_observed_muted &&
                              (slot_active || (slot_warm && slot_is_player &&
                                               (bank.is_custom_only || replace_dj || bank.last_observed_is_music)));

    if (!preduck_elig) {
        g_preduck_table.disarm_station(bank.primary_hash);
        if (bank.secondary_hash != 0u) g_preduck_table.disarm_station(bank.secondary_hash);
    }

    if (!g_cfg.hud_text_override.load(std::memory_order_relaxed) || g_nat_set_text_label == 0u) {
        // Still keep on_air_custom + preduck_eligible up to date even when HudTextOverride=0!
        g_hud_pool.set_station_preduck_only(bank_idx, true, preduck_elig);
        return;
    }

    uint32_t out_s = 0u;
    uint32_t out_a = 0u;
    const bool ok = g_hud_pool.publish_station(
        bank_idx,
        tr.title,
        tr.artist,
        force_override,
        preduck_elig,
        g_active_vanilla_song_hashes.data(),
        g_active_vanilla_song_count,
        [](uint32_t h, const std::string& t) { return set_vise_text_label(h, t); },
        [](uint32_t h) { clear_vise_text_label(h); },
        out_s,
        out_a);
    if (!ok) {
        static uint32_t s_hud_fail_logs = 0u;
        if (s_hud_fail_logs < 8u) {
            ++s_hud_fail_logs;
            log_line(VISE_LOG_WARN, true, "HUD publish failed for station %s (nat_set=0x%llX)",
                     bank.display_name.c_str(), static_cast<unsigned long long>(g_nat_set_text_label));
        }
    }
}

void release_stream_slot(size_t s)
{
    if (s >= kMaxActiveStreams) return;
    auto& ctrl  = g_ctrl_slots[s];
    auto& audio = g_audio_slots[s];

    const uint16_t old_sid = audio.sound_id.load(std::memory_order_relaxed);
    const size_t   old_bank = ctrl.bank_idx;

    if (ctrl.allocated || audio.state.load(std::memory_order_relaxed) != static_cast<uint8_t>(StreamSlotState::Inactive)) {
        const uint64_t stop_gen = ++g_next_gen;
        audio.state.store(static_cast<uint8_t>(StreamSlotState::Inactive), std::memory_order_release);
        audio.sound_id.store(0xFFFFu, std::memory_order_release);
        audio.station_hash.store(0u, std::memory_order_release);
        audio.active_gen.store(0u, std::memory_order_release);
        g_streamer.stop_playback(s, stop_gen);
    }
    if (old_sid != 0xFFFFu) {
        g_preduck_table.disarm_sound_id(old_sid);
    }
    ctrl = StreamControlSlot{};

    if (old_bank < g_station_banks.size()) {
        publish_bank_hud_state(old_bank);
    }
}

void stop_all_stream_slots(bool allow_natives = true)
{
    g_preduck_table.clear_all();
    for (size_t s = 0; s < kMaxActiveStreams; ++s) {
        auto& ctrl  = g_ctrl_slots[s];
        auto& audio = g_audio_slots[s];
        if (ctrl.allocated || audio.state.load(std::memory_order_relaxed) != static_cast<uint8_t>(StreamSlotState::Inactive)) {
            const uint64_t stop_gen = ++g_next_gen;
            audio.state.store(static_cast<uint8_t>(StreamSlotState::Inactive), std::memory_order_release);
            audio.sound_id.store(0xFFFFu, std::memory_order_release);
            audio.station_hash.store(0u, std::memory_order_release);
            audio.active_gen.store(0u, std::memory_order_release);
            g_streamer.stop_playback(s, stop_gen);
        }
        ctrl = StreamControlSlot{};
    }
    if (!allow_natives) {
        clear_all_hud_labels(false);
    }
}

void warm_retain_all_slots_for_cutscene(uint64_t now_ms)
{
    g_audio_suppressed.store(true, std::memory_order_release);
    g_was_audio_suppressed = true;
    g_preduck_table.clear_all();
    g_hud_pool.clear_all_preduck_eligible();
    for (size_t s = 0; s < kMaxActiveStreams; ++s) {
        auto& ctrl  = g_ctrl_slots[s];
        auto& audio = g_audio_slots[s];
        if (!ctrl.allocated) continue;

        // Silence audio output cleanly during cutscenes (so zero custom music bleeds over dialogue),
        // while keeping the decoded buffer warm up to kWarmRetainMs for instant post-vignette resume.
        audio.state.store(static_cast<uint8_t>(StreamSlotState::Inactive), std::memory_order_release);
        audio.sound_id.store(0xFFFFu, std::memory_order_release);
        if (!ctrl.is_warm_retained) {
            ctrl.is_warm_retained = true;
            ctrl.warm_since_ms    = now_ms;
            ctrl.warm_clock_ms    = g_radio_clock_ms;
        } else if ((now_ms - ctrl.warm_since_ms) > kWarmRetainMs) {
            release_stream_slot(s);
        }
    }
}

size_t allocate_stream_slot(size_t bank_idx, bool is_player_priority)
{
    const size_t existing = find_slot_by_bank(bank_idx);
    if (existing < kMaxActiveStreams) {
        return existing;
    }

    // 1. Free slot
    for (size_t s = 0; s < kMaxActiveStreams; ++s) {
        if (!g_ctrl_slots[s].allocated) return s;
    }

    // 2. Oldest warm-retained slot (prefer non-player warm first)
    size_t best_warm = kMaxActiveStreams;
    for (size_t s = 0; s < kMaxActiveStreams; ++s) {
        if (!g_ctrl_slots[s].is_warm_retained) continue;
        if (best_warm == kMaxActiveStreams ||
            (!g_ctrl_slots[s].is_player_priority && g_ctrl_slots[best_warm].is_player_priority) ||
            (g_ctrl_slots[s].is_player_priority == g_ctrl_slots[best_warm].is_player_priority &&
             g_ctrl_slots[s].warm_since_ms < g_ctrl_slots[best_warm].warm_since_ms)) {
            best_warm = s;
        }
    }
    if (best_warm < kMaxActiveStreams) {
        release_stream_slot(best_warm);
        return best_warm;
    }

    // 3. Player priority may evict oldest non-player world slot
    if (is_player_priority) {
        size_t victim = kMaxActiveStreams;
        for (size_t s = 0; s < kMaxActiveStreams; ++s) {
            if (g_ctrl_slots[s].is_player_priority) continue;
            if (victim == kMaxActiveStreams || g_ctrl_slots[s].last_audible_ms < g_ctrl_slots[victim].last_audible_ms) {
                victim = s;
            }
        }
        if (victim < kMaxActiveStreams) {
            release_stream_slot(victim);
            return victim;
        }
    }

    return kMaxActiveStreams;
}

bool start_custom_track_in_slot(size_t s,
                                size_t bank_idx,
                                size_t tr_idx,
                                uint64_t seek_ms,
                                uint32_t station_hash,
                                uint16_t sound_id,
                                bool is_player_priority,
                                bool preduck_from_zero,
                                bool resumed_same_track,
                                uint64_t now_ms)
{
    if (s >= kMaxActiveStreams || bank_idx >= g_station_banks.size()) return false;
    StationBank& bank = g_station_banks[bank_idx];
    if (tr_idx >= bank.tracks.size()) return false;

    const TrackEntry& tr = bank.tracks[tr_idx];
    const uint64_t gen = ++g_next_gen;
    const uint64_t effective_seek_ms = (seek_ms >= 250u) ? seek_ms : 0u;

    auto& ctrl  = g_ctrl_slots[s];
    auto& audio = g_audio_slots[s];

    ctrl.allocated                 = true;
    ctrl.is_warm_retained          = false;
    ctrl.is_player_priority        = is_player_priority;
    ctrl.pending_next_custom       = (sound_id == 0xFFFFu);
    ctrl.station_hash              = station_hash;
    ctrl.bank_idx                  = bank_idx;
    ctrl.track_idx                 = tr_idx;
    ctrl.playing_gen               = gen;
    ctrl.last_audible_ms           = now_ms;
    ctrl.sound_id_missing_since_ms = (sound_id == 0xFFFFu) ? now_ms : 0u;

    audio.track_gain_db.store(tr.gain_db, std::memory_order_relaxed);
    audio.preduck_from_zero.store(preduck_from_zero ? 1u : 0u, std::memory_order_relaxed);
    audio.station_hash.store(station_hash, std::memory_order_relaxed);
    audio.sound_id.store(sound_id, std::memory_order_release);
    audio.active_gen.store(gen, std::memory_order_release);
    audio.state.store(
        static_cast<uint8_t>((sound_id != 0xFFFFu) ? StreamSlotState::ActiveCustom : StreamSlotState::PreDuckOnly),
        std::memory_order_release);

    if (sound_id != 0xFFFFu) {
        g_preduck_table.disarm_sound_id(sound_id);
    }
    publish_bank_hud_state(bank_idx);

    g_streamer.request_track(s, tr.full_path, gen, effective_seek_ms, is_player_priority);
    ++g_custom_tracks_started;
    if (!is_player_priority) {
        g_world_streams_started.fetch_add(1u, std::memory_order_relaxed);
    }
    if (effective_seek_ms > 0u) {
        g_live_seeks_performed.fetch_add(1u, std::memory_order_relaxed);
    }

    const StationHudLookup hud_now = g_hud_pool.lookup_by_station_hash(station_hash);
    log_line(VISE_LOG_INFO, true,
             "[slot %zu/%s] %s custom track on %s: \"%s - %s\" (seek=%llums dur=%llums gain=%+.1fdB sound_id=%u hud=0x%08X gen=%llu preduck0=%d pd=%llu/%llu hud_hits=%llu mix=%llu)",
             s,
             is_player_priority ? "player" : "world",
             resumed_same_track ? "resuming" : "playing",
             bank.display_name.c_str(),
             tr.artist.c_str(),
             tr.title.c_str(),
             static_cast<unsigned long long>(effective_seek_ms),
             static_cast<unsigned long long>(tr.duration_ms),
             tr.gain_db,
             static_cast<unsigned>(sound_id),
             hud_now.song_hash,
             static_cast<unsigned long long>(gen),
             preduck_from_zero ? 1 : 0,
             static_cast<unsigned long long>(g_preduck_arms.load(std::memory_order_relaxed)),
             static_cast<unsigned long long>(g_preduck_blocks_silenced.load(std::memory_order_relaxed)),
             static_cast<unsigned long long>(g_hud_overrides_served.load(std::memory_order_relaxed)),
             static_cast<unsigned long long>(g_mixer_frames_injected.load(std::memory_order_relaxed)));
    return true;
}

// ---- Universal World Radio Probe (script thread only, ONE g_AudioScriptLock, ZERO VirtualQuery)

bool read_station_hash_from_station(void* station, uint32_t& out_hash) noexcept
{
    out_hash = 0u;
    if (!station) return false;
    void* st_meta = nullptr;
    if (!safe_read_pod(reinterpret_cast<uint64_t>(station) + kOffStationMetaPtr, st_meta) || !st_meta) {
        return false;
    }
    return safe_read_pod(reinterpret_cast<uint64_t>(st_meta) + kOffMetaNameHash, out_hash) && out_hash != 0u;
}

bool read_player_slot_info_locked(void* slot, bool& out_radio_on, uint32_t& out_station_hash) noexcept
{
    out_radio_on     = false;
    out_station_hash = 0u;
    if (!slot) return false;
    const uint64_t slot_addr = reinterpret_cast<uint64_t>(slot);
    uint8_t on_byte = 0u;
    if (!safe_read_pod(slot_addr + kOffSlotRadioIsOn, on_byte) || on_byte == 0u) {
        return false;
    }
    out_radio_on = true;
    void* station = nullptr;
    if (!safe_read_pod(slot_addr + kOffSlotStationPtr, station) || !station) {
        return true;
    }
    (void)read_station_hash_from_station(station, out_station_hash);
    return true;
}

struct WorldRadioProbe {
    bool     player_radio_on         = false;
    bool     player_from_outside_veh = false;
    uint32_t player_station_hash     = 0u;
    size_t   count                   = 0u;
    std::array<WorldStationSnapshot, kMaxStationHudSlots> stations{};
    size_t   vanilla_song_count      = 0u;
    std::array<uint32_t, kMaxStationHudSlots> vanilla_song_hashes{};
};

void reset_dipped_track_mix_locked(void* track, uint16_t sid)
{
    if (!track || sid == 0xFFFFu) return;
    const auto orig_apply = std::atomic_ref<RadioTrackApplyMixFn>(g_orig_apply_mix).load(std::memory_order_acquire);
    if (!orig_apply) return;

    const uint64_t tr_addr = reinterpret_cast<uint64_t>(track);
    uint64_t vtbl = 0u;
    if (!safe_read_pod(tr_addr, vtbl) || vtbl != (g_image_base + kRvaVtTrackType1)) return;

    float vol_db = 0.0f;
    if (!safe_read_pod(tr_addr + kOffTrack1MixVolDb, vol_db) || !std::isfinite(vol_db) || vol_db >= -0.01f) {
        return;
    }
    orig_apply(track, &kNeutralRadioTrackMixParams);
    g_mix_overrides_applied.fetch_add(1u, std::memory_order_relaxed);
    if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
        log_line(VISE_LOG_DEBUG, false,
                 "cleared stale TrackType1 transition dip on sound_id=%u (was %+.2fdB -> 0.00dB)",
                 static_cast<unsigned>(sid), vol_db);
    }
}

WorldRadioProbe probe_all_world_stations(const vise::NativeHandle* outside_veh_fallback)
{
    WorldRadioProbe out{};
    if (!g_get_player_radio_slot || !g_get_current_track || !g_get_track_text_id ||
        !g_audio_lock || !g_audio_unlock) {
        return out;
    }

    void* radio_entity = nullptr;
    if (!safe_read_pod(g_image_base + kRvaRadioAudioEntityPtr, radio_entity) ||
        !radio_entity || !is_canonical_user_addr(reinterpret_cast<uint64_t>(radio_entity), 0x1000u)) {
        return out;
    }
    const uint64_t re_addr = reinterpret_cast<uint64_t>(radio_entity);

    void* const lock_obj = reinterpret_cast<void*>(g_image_base + kRvaAudioScriptLock);
    g_audio_lock(lock_obj);

    // 1. Identify player's active radio slot (covers BOTH player car AND player earbuds!).
    void* pslot = g_get_player_radio_slot(radio_entity);
    if (pslot) {
        (void)read_player_slot_info_locked(pslot, out.player_radio_on, out.player_station_hash);
    }
    // Outside-car fallback (double-tap Y engine/radio left running):
    if ((!out.player_radio_on || out.player_station_hash == 0u) &&
        outside_veh_fallback && outside_veh_fallback->valid() &&
        g_resolve_entity_handle && g_get_entity_radio_slot) {
        void* const ent = g_resolve_entity_handle(outside_veh_fallback);
        if (ent && is_canonical_user_addr(reinterpret_cast<uint64_t>(ent), 0x40u)) {
            void* const vslot = g_get_entity_radio_slot(ent);
            bool v_on = false;
            uint32_t v_hash = 0u;
            if (vslot && read_player_slot_info_locked(vslot, v_on, v_hash) && v_on && v_hash != 0u) {
                out.player_radio_on         = true;
                out.player_station_hash     = v_hash;
                out.player_from_outside_veh = true;
            }
        }
    }

    // 2. Enumerate ALL stations in g_RadioAudioEntity ([+0x840] count, [+0x040+i*8] audRadioStation*).
    uint32_t num_stations = 0u;
    if (safe_read_pod(re_addr + kOffRadioEntityNumSt, num_stations) && num_stations > 0u) {
        if (num_stations > 64u) num_stations = 64u;
        for (uint32_t i = 0u; i < num_stations && out.count < kMaxStationHudSlots; ++i) {
            void* station = nullptr;
            if (!safe_read_pod(re_addr + kOffRadioEntityStations + static_cast<size_t>(i) * 8u, station) || !station) {
                continue;
            }
            const uint64_t st_addr = reinterpret_cast<uint64_t>(station);
            if (!is_canonical_user_addr(st_addr, 0x660u)) continue;

            uint32_t st_hash = 0u;
            if (!read_station_hash_from_station(station, st_hash)) continue;

            void* const track = g_get_current_track(station);
            uint32_t track_tid = 0u;
            if (track && is_canonical_user_addr(reinterpret_cast<uint64_t>(track), 0x310u)) {
                track_tid = g_get_track_text_id(track);
                if (track_tid > 1u && out.vanilla_song_count < kMaxStationHudSlots) {
                    const uint32_t vsong = HudLabelPool::pair_from_text_id(track_tid).song_hash;
                    if (vsong != 0u) {
                        out.vanilla_song_hashes[out.vanilla_song_count++] = vsong;
                    }
                }
            }

            const auto bank_it = g_hash_to_bank.find(st_hash);
            if (bank_it == g_hash_to_bank.end()) continue;

            WorldStationSnapshot snap{};
            snap.bank_idx       = bank_it->second;
            snap.station_hash   = st_hash;
            snap.is_player_slot = (out.player_radio_on && st_hash == out.player_station_hash);
            snap.from_outside_veh = snap.is_player_slot && out.player_from_outside_veh;

            int32_t stream_slot = -1;
            uint8_t muted       = 0u;
            (void)safe_read_pod(st_addr + kOffStationStreamSlot, stream_slot);
            (void)safe_read_pod(st_addr + kOffStationMutedFlag, muted);
            snap.stream_slot_idx = stream_slot;
            snap.muted_byte      = muted;
            // Require actual active engine stream slot (stream_slot != -1) and unmuted state:
            // never force outside_veh audible when out of range (stream_slot == -1)!
            snap.is_audible      = (stream_slot != -1 && muted == 0u);

            if (track && is_canonical_user_addr(reinterpret_cast<uint64_t>(track), 0x310u)) {
                snap.has_track = true;
                const uint64_t tr_addr = reinterpret_cast<uint64_t>(track);

                void* sync_obj = nullptr;
                if (safe_read_pod(tr_addr + kOffTrackSyncPtr, sync_obj) && sync_obj) {
                    uint16_t sid = 0xFFFFu;
                    if (safe_read_pod(reinterpret_cast<uint64_t>(sync_obj) + kOffTrackSyncSoundId, sid)) {
                        snap.sound_id = sid;
                    }
                }

                uint64_t tr_vtbl = 0u;
                if (safe_read_pod(tr_addr, tr_vtbl) && tr_vtbl == (g_image_base + kRvaVtTrackType1)) {
                    float mix_vol_db = 0.0f;
                    if (safe_read_pod(tr_addr + kOffTrack1MixVolDb, mix_vol_db) && std::isfinite(mix_vol_db)) {
                        snap.track_mix_vol_db = mix_vol_db;
                    }
                }

                void* sound_meta = nullptr;
                if (safe_read_pod(tr_addr + kOffTrackSoundMetaPtr, sound_meta) && sound_meta) {
                    uint32_t tsh = 0u;
                    if (safe_read_pod(reinterpret_cast<uint64_t>(sound_meta) + kOffMetaNameHash, tsh)) {
                        snap.track_sound_hash = tsh;
                    }
                }

                snap.track_text_id = track_tid;

                // If this bank already owns an active custom slot and vanilla left a transition dip,
                // reset it right here while we already hold g_AudioScriptLock!
                if (snap.is_audible && snap.sound_id != 0xFFFFu && snap.track_mix_vol_db < -0.01f &&
                    is_bank_actively_streaming(snap.bank_idx)) {
                    reset_dipped_track_mix_locked(track, snap.sound_id);
                    snap.track_mix_vol_db = 0.0f;
                }
            }

            out.stations[out.count++] = snap;
        }
    }

    g_audio_unlock(lock_obj);
    return out;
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
    if (!is_canonical_user_addr(reinterpret_cast<uint64_t>(mix_mgr), kOffMixMgrBufBase + sizeof(void*))) return false;
    out_buf_base = *reinterpret_cast<float* const*>(
        static_cast<const uint8_t*>(mix_mgr) + kOffMixMgrBufBase);
    if (!is_canonical_user_addr(reinterpret_cast<uint64_t>(out_buf_base), kMixerFrameSize * sizeof(float))) return false;

    out_ch0 = out_buf_base + (static_cast<size_t>(buf_id_0) << 8);
    out_ch1 = (out_num_ch >= 2u && buf_id_1 != 0xFFFFu)
        ? (out_buf_base + (static_cast<size_t>(buf_id_1) << 8))
        : nullptr;
    return true;
}

inline void zero_extra_channels(const uint8_t* wp_bytes, uint16_t num_ch, float* buf_base) noexcept
{
    for (uint16_t c = 2u; c < num_ch; ++c) {
        const uint16_t bid = *reinterpret_cast<const uint16_t*>(wp_bytes + kOffWpMixBufIds + c * 2u);
        if (bid != 0xFFFFu) {
            std::memset(buf_base + (static_cast<size_t>(bid) << 8), 0, kMixerFrameSize * sizeof(float));
        }
    }
}

uint8_t __fastcall detour_generate_frame(void* wp)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<WavePlayerGenerateFn>(g_orig_generate).load(std::memory_order_acquire);
    if (!orig_fn) return 0u;
    const uint8_t ok = orig_fn(wp);
    if (g_shutting_down.load(std::memory_order_acquire) ||
        ok == 0u || !is_canonical_user_addr(reinterpret_cast<uint64_t>(wp), kOffWpHeadroomDb + sizeof(float))) {
        return ok;
    }

    const auto* wp_bytes = static_cast<const uint8_t*>(wp);
    const uint16_t sound_id = *reinterpret_cast<const uint16_t*>(wp_bytes + kOffWpSoundId);
    if (sound_id == 0xFFFFu) {
        return ok;
    }

    const uint32_t fade_frames = static_cast<uint32_t>(
        std::clamp(g_cfg.fade_ms.load(std::memory_order_relaxed), 5, 250)) * (kRadioSampleRate / 1000u);
    const bool enabled = g_cfg.enabled.load(std::memory_order_relaxed);

    // 1. Active / PreDuck multi-station pool lookup (kMaxActiveStreams = 4).
    if (enabled) {
        for (size_t s = 0; s < kMaxActiveStreams; ++s) {
            const auto st = static_cast<StreamSlotState>(g_audio_slots[s].state.load(std::memory_order_acquire));
            if (st == StreamSlotState::Inactive) continue;
            if (g_audio_slots[s].sound_id.load(std::memory_order_acquire) != sound_id) continue;

            uint16_t num_ch = 0u;
            float* buf_base = nullptr;
            float* ch0 = nullptr;
            float* ch1 = nullptr;
            if (!resolve_wave_mix_buffers(wp_bytes, num_ch, buf_base, ch0, ch1)) {
                return ok;
            }

            if (st == StreamSlotState::PreDuckOnly) {
                g_pacers[s].process_preduck_wave(sound_id, ch0, ch1);
                zero_extra_channels(wp_bytes, num_ch, buf_base);
                g_preduck_blocks_silenced.fetch_add(1u, std::memory_order_relaxed);
                return ok;
            }

            const float user_gain_db = g_cfg.master_gain_db.load(std::memory_order_relaxed) +
                                       g_audio_slots[s].track_gain_db.load(std::memory_order_relaxed);
            const float user_gain_lin = db_to_linear(user_gain_db);
            const float native_headroom = *reinterpret_cast<const float*>(wp_bytes + kOffWpHeadroomDb);
            if (std::isfinite(native_headroom)) {
                g_debug_last_headroom_db.store(native_headroom, std::memory_order_relaxed);
            }
            const float headroom_comp_lin = compute_headroom_comp_linear(
                native_headroom, g_cfg.compensate_headroom.load(std::memory_order_relaxed));

            uint32_t mix_frame = 0u;
            const bool has_mix_frame = read_audio_mix_frame(mix_frame);
            const uint64_t cur_gen   = g_audio_slots[s].active_gen.load(std::memory_order_acquire);
            const bool preduck_zero  = (g_audio_slots[s].preduck_from_zero.load(std::memory_order_relaxed) != 0u);

            const ActiveWaveOutcome outcome = g_pacers[s].process_active_wave(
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
                [s](float* out_l, float* out_r, uint32_t frames, uint64_t gen, bool& out_eof) noexcept {
                    return g_streamer.pop_for_mixer(s, out_l, out_r, frames, gen, out_eof);
                },
                preduck_zero);

            if (outcome == ActiveWaveOutcome::PassThroughDucked) {
                if (preduck_zero) {
                    zero_extra_channels(wp_bytes, num_ch, buf_base);
                }
                return ok;
            }

            zero_extra_channels(wp_bytes, num_ch, buf_base);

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

        // 2. Sample-0 audio-thread Pre-Duck Table (before script tick promotes a newly streaming sound_id).
        if (!g_audio_suppressed.load(std::memory_order_acquire) && g_preduck_table.has_any()) {
            uint32_t mix_frame = 0u;
            const bool has_mix_frame = read_audio_mix_frame(mix_frame);
            uint32_t armed_st_hash = 0u;
            if (g_preduck_table.should_preduck_station(sound_id, mix_frame, has_mix_frame, armed_st_hash) &&
                armed_st_hash != 0u &&
                g_hud_pool.is_station_preduck_eligible(armed_st_hash)) {
                uint16_t num_ch = 0u;
                float* buf_base = nullptr;
                float* ch0 = nullptr;
                float* ch1 = nullptr;
                if (resolve_wave_mix_buffers(wp_bytes, num_ch, buf_base, ch0, ch1)) {
                    for (uint32_t i = 0u; i < kMixerFrameSize; ++i) {
                        ch0[i] = 0.0f;
                        if (ch1) ch1[i] = 0.0f;
                    }
                    zero_extra_channels(wp_bytes, num_ch, buf_base);
                    g_preduck_blocks_silenced.fetch_add(1u, std::memory_order_relaxed);
                }
                return ok;
            }
        }
    }

    // 3. Smooth per-mix-frame vanilla release fade-back for any inactive slot that just finished custom playback.
    uint32_t mix_frame = 0u;
    bool got_mix_frame = false;
    bool has_mix_frame = false;
    for (size_t s = 0; s < kMaxActiveStreams; ++s) {
        if (enabled && g_audio_slots[s].state.load(std::memory_order_acquire) != static_cast<uint8_t>(StreamSlotState::Inactive)) {
            continue;
        }
        if (!g_pacers[s].needs_inactive_work()) continue;
        if (!got_mix_frame) {
            has_mix_frame = read_audio_mix_frame(mix_frame);
            got_mix_frame = true;
        }
        float* buf_base = nullptr;
        float* ch0 = nullptr;
        float* ch1 = nullptr;
        uint16_t num_ch = 0u;
        if (sound_id == g_pacers[s].pending_release_sound_id()) {
            (void)resolve_wave_mix_buffers(wp_bytes, num_ch, buf_base, ch0, ch1);
        }
        g_pacers[s].process_inactive_wave(mix_frame, has_mix_frame, sound_id, fade_frames, ch0, ch1);
    }

    return ok;
}

// ---- Hooks 2 & 3: Zero-Flicker Frame-0 HUD Song & Artist text hashes (0x04C0BBD0 / 0x04C0BD00) -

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

// Resolves the tuned station hash for ANY entity handle inside FindEntityRadioSongText/ArtistText
// (where g_AudioScriptLock is already held by the native wrapper). Calls GTA VI's exact 2-branch
// GetEntityRadioStation_Impl (0x04C08790: ECS radio emitter 0x01977810->0x0245D1B0 + slot
// 0x01BE5130) — 100% identical to FindEntityRadioSongText (0x04C0BBD0). Zero syscalls, zero locks.
uint32_t resolve_entity_station_hash_locked(const void* entity_handle_pair) noexcept
{
    if (!is_canonical_user_addr(reinterpret_cast<uint64_t>(entity_handle_pair), sizeof(vise::NativeHandle))) {
        return 0u;
    }
    const auto* nh = static_cast<const vise::NativeHandle*>(entity_handle_pair);
    if (nh->lo != 0u && g_get_entity_radio_station) {
        uint32_t st_hash = 0u;
        g_get_entity_radio_station(&st_hash, nh);
        if (st_hash != 0u) {
            return st_hash;
        }
    }

    // Fallback for player ped/vehicle when entity radio slot goes through g_RadioAudioEntity.
    // Strictly checks [slot + kOffSlotRadioIsOn] so turning the radio OFF never leaks custom HUD text!
    if (matches_player_entity_handle(entity_handle_pair) && g_get_player_radio_slot) {
        void* radio_entity = nullptr;
        if (safe_read_pod(g_image_base + kRvaRadioAudioEntityPtr, radio_entity) &&
            radio_entity && is_canonical_user_addr(reinterpret_cast<uint64_t>(radio_entity), 0x1000u)) {
            void* const slot = g_get_player_radio_slot(radio_entity);
            bool is_on = false;
            uint32_t sh = 0u;
            if (slot && read_player_slot_info_locked(slot, is_on, sh) && is_on && sh != 0u) {
                return sh;
            }
        }
    }
    return 0u;
}

uint32_t __fastcall detour_find_song_text(const void* entity_handle_pair)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<FindEntityRadioTextFn>(g_orig_song_text).load(std::memory_order_acquire);
    if (!orig_fn) return 0u;
    const uint32_t orig = orig_fn(entity_handle_pair);
    if (g_shutting_down.load(std::memory_order_acquire) ||
        !g_cfg.enabled.load(std::memory_order_relaxed) ||
        !g_cfg.hud_text_override.load(std::memory_order_relaxed)) {
        return orig;
    }

    const uint32_t st_hash = resolve_entity_station_hash_locked(entity_handle_pair);
    if (st_hash != 0u) {
        const StationHudLookup lu = g_hud_pool.lookup_by_station_hash(st_hash);
        if (lu.found && lu.on_air_custom && lu.song_hash != 0u &&
            (lu.force_override || orig != 0u)) {
            g_hud_overrides_served.fetch_add(1u, std::memory_order_relaxed);
            return lu.song_hash;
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
    if (g_shutting_down.load(std::memory_order_acquire) ||
        !g_cfg.enabled.load(std::memory_order_relaxed) ||
        !g_cfg.hud_text_override.load(std::memory_order_relaxed)) {
        return orig;
    }

    const uint32_t st_hash = resolve_entity_station_hash_locked(entity_handle_pair);
    if (st_hash != 0u) {
        const StationHudLookup lu = g_hud_pool.lookup_by_station_hash(st_hash);
        if (lu.found && lu.on_air_custom && lu.artist_hash != 0u &&
            (lu.force_override || orig != 0u)) {
            return lu.artist_hash;
        }
    }
    return orig;
}

// ---- Hook 4: Multi-station TrackType1 transition mix neutralizer + Sample-0 Pre-Duck Arming ---

inline bool is_sound_id_in_active_pool(uint16_t sid) noexcept
{
    if (sid == 0xFFFFu) return false;
    for (size_t s = 0; s < kMaxActiveStreams; ++s) {
        if (g_audio_slots[s].state.load(std::memory_order_acquire) != static_cast<uint8_t>(StreamSlotState::Inactive) &&
            g_audio_slots[s].sound_id.load(std::memory_order_acquire) == sid) {
            return true;
        }
    }
    return false;
}

void __fastcall detour_apply_transition_mix(void* radio_track, const RadioTrackMixParams* mix_params)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<RadioTrackApplyMixFn>(g_orig_apply_mix).load(std::memory_order_acquire);
    if (!orig_fn) return;

    if (!g_shutting_down.load(std::memory_order_acquire) &&
        !g_audio_suppressed.load(std::memory_order_acquire) &&
        radio_track && mix_params &&
        g_cfg.enabled.load(std::memory_order_relaxed)) {
        const uint64_t tr_addr = reinterpret_cast<uint64_t>(radio_track);
        void* sync_obj = nullptr;
        uint16_t sid = 0xFFFFu;
        if (safe_read_pod(tr_addr + kOffTrackSyncPtr, sync_obj) && sync_obj &&
            safe_read_pod(reinterpret_cast<uint64_t>(sync_obj) + kOffTrackSyncSoundId, sid) &&
            sid != 0xFFFFu) {
            if (is_sound_id_in_active_pool(sid)) {
                g_mix_overrides_applied.fetch_add(1u, std::memory_order_relaxed);
                orig_fn(radio_track, &kNeutralRadioTrackMixParams);
                return;
            }

            // Sample-0 Pre-Duck arming ONLY for actively streaming, unmuted stations that have
            // an active/warm custom track eligible for pre-ducking (NEVER during silence/cutscenes/DJ).
            void* station = nullptr;
            uint32_t st_hash = 0u;
            if (safe_read_pod(reinterpret_cast<uint64_t>(sync_obj) + kOffTrackSyncStationPtr, station) &&
                station &&
                is_canonical_user_addr(reinterpret_cast<uint64_t>(station), 0x660u)) {
                const uint64_t st_addr = reinterpret_cast<uint64_t>(station);
                int32_t stream_slot = -1;
                uint8_t muted = 1u;
                if (safe_read_pod(st_addr + kOffStationStreamSlot, stream_slot) &&
                    safe_read_pod(st_addr + kOffStationMutedFlag, muted) &&
                    stream_slot != -1 && muted == 0u &&
                    read_station_hash_from_station(station, st_hash) &&
                    g_hud_pool.is_station_preduck_eligible(st_hash)) {
                    uint32_t mix_frame = 0u;
                    const bool has_mix_frame = read_audio_mix_frame(mix_frame);
                    if (g_preduck_table.arm(sid, st_hash, mix_frame, has_mix_frame)) {
                        g_preduck_arms.fetch_add(1u, std::memory_order_relaxed);
                    }
                    g_mix_overrides_applied.fetch_add(1u, std::memory_order_relaxed);
                    orig_fn(radio_track, &kNeutralRadioTrackMixParams);
                    return;
                }
            }
        }
    }

    orig_fn(radio_track, mix_params);
}

// ---- Hook 5: Multi-station TrackType3 DJ talkover ducking neutralizer (0x00B18800) ------------

float __fastcall detour_track3_get_ducking_db(void* track3_outer)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<Track3GetDuckingDbFn>(g_orig_dj_duck).load(std::memory_order_acquire);
    if (!orig_fn) return 0.0f;

    if (!g_shutting_down.load(std::memory_order_acquire) &&
        !g_audio_suppressed.load(std::memory_order_acquire) &&
        track3_outer &&
        g_cfg.enabled.load(std::memory_order_relaxed)) {
        const uint64_t outer_addr = reinterpret_cast<uint64_t>(track3_outer);
        void* sync_obj = nullptr;
        uint16_t sid = 0xFFFFu;
        if (safe_read_pod(outer_addr + kOffTrack3OuterSyncPtr, sync_obj) && sync_obj &&
            safe_read_pod(reinterpret_cast<uint64_t>(sync_obj) + kOffTrackSyncSoundId, sid) &&
            sid != 0xFFFFu) {
            if (is_sound_id_in_active_pool(sid)) {
                g_dj_ducks_blocked.fetch_add(1u, std::memory_order_relaxed);
                return 0.0f;
            }
            if (g_preduck_table.has_any()) {
                uint32_t mix_frame = 0u;
                const bool has_mix_frame = read_audio_mix_frame(mix_frame);
                uint32_t armed_st_hash = 0u;
                if (g_preduck_table.should_preduck_station(sid, mix_frame, has_mix_frame, armed_st_hash) &&
                    armed_st_hash != 0u &&
                    g_hud_pool.is_station_preduck_eligible(armed_st_hash)) {
                    g_dj_ducks_blocked.fetch_add(1u, std::memory_order_relaxed);
                    return 0.0f;
                }
            }
        }
    }

    return orig_fn(track3_outer);
}

// ---- Pre-seeding & continuous background broadcast clock maintenance (script thread) ----------

void sync_all_station_clocks_and_hud(uint64_t now_ms, bool force_all)
{
    const bool shuffle = g_cfg.shuffle.load(std::memory_order_relaxed);
    if (!g_clocks_preseeded) {
        g_clocks_preseeded      = true;
        g_last_bg_clock_sync_ms = now_ms;
        for (size_t b = 0; b < g_station_banks.size(); ++b) {
            auto& bank = g_station_banks[b];
            if (!bank.clock.state().initialized) {
                (void)bank.clock.resolve_at(
                    g_radio_clock_ms,
                    bank.tracks,
                    bank.selector,
                    shuffle,
                    is_always_custom_station(bank),
                    [&]() { return should_inject_custom_track(bank); });
            }
            publish_bank_hud_state(b);
        }
        return;
    }

    if (!force_all && (now_ms - g_last_bg_clock_sync_ms) < 250u) {
        return;
    }
    g_last_bg_clock_sync_ms = now_ms;

    for (size_t b = 0; b < g_station_banks.size(); ++b) {
        auto& bank = g_station_banks[b];
        if (is_bank_actively_streaming(b) || bank.was_audible_vanilla) {
            continue; // Active stream EOF or live vanilla track_changed drives rollover directly
        }
        const BroadcastState& bs = bank.clock.state();
        if (!bs.initialized) {
            (void)bank.clock.resolve_at(
                g_radio_clock_ms,
                bank.tracks,
                bank.selector,
                shuffle,
                is_always_custom_station(bank),
                [&]() { return should_inject_custom_track(bank); });
            publish_bank_hud_state(b);
            continue;
        }
        const uint64_t dur = (bs.slot_duration_ms > 0u)
            ? bs.slot_duration_ms
            : (bs.active_is_custom ? kFallbackTrackDurationMs : kDefaultVanillaSlotMs);
        const uint64_t cutoff = (dur > kSeekEndGuardMs) ? (dur - kSeekEndGuardMs) : dur;
        const uint64_t elapsed = (g_radio_clock_ms >= bs.slot_started_ms)
            ? (g_radio_clock_ms - bs.slot_started_ms)
            : 0u;
        if (elapsed >= cutoff) {
            (void)bank.clock.resolve_at(
                g_radio_clock_ms,
                bank.tracks,
                bank.selector,
                shuffle,
                is_always_custom_station(bank),
                [&]() { return should_inject_custom_track(bank); });
            publish_bank_hud_state(b);
        } else if (bs.active_is_custom &&
                   g_cfg.hud_text_override.load(std::memory_order_relaxed) &&
                   g_nat_set_text_label != 0u &&
                   g_hud_pool.lookup_by_station_hash(bank.primary_hash).song_hash == 0u) {
            // Self-heal if initial VISE text label publish failed before table initialization.
            publish_bank_hud_state(b);
        }
    }
}

// ---- Optional foreground hotkeys --------------------------------------------------------------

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
            if (!next) {
                stop_all_stream_slots(true);
                clear_all_hud_labels(true);
            } else {
                sync_all_station_clocks_and_hud(now_ms, true);
            }
        }
        g_toggle_was_down = down;
    }

    if (reload_vk > 0) {
        const bool down = fg && ((GetAsyncKeyState(reload_vk) & 0x8000) != 0);
        if (down && !g_reload_was_down) {
            stop_all_stream_slots(true);
            clear_all_hud_labels(true);
            scan_library();
            enqueue_library_duration_probes();
            sync_all_station_clocks_and_hud(now_ms, true);
        }
        g_reload_was_down = down;
    }

    if (next_vk > 0) {
        const bool down = fg && ((GetAsyncKeyState(next_vk) & 0x8000) != 0);
        if (down && !g_next_was_down) {
            // Skip track on player's active custom stream slot
            for (size_t s = 0; s < kMaxActiveStreams; ++s) {
                auto& ctrl = g_ctrl_slots[s];
                if (!ctrl.allocated || ctrl.is_warm_retained || !ctrl.is_player_priority) continue;
                const uint16_t sid = g_audio_slots[s].sound_id.load(std::memory_order_acquire);
                if (sid != 0xFFFFu && ctrl.bank_idx < g_station_banks.size()) {
                    StationBank& bank = g_station_banks[ctrl.bank_idx];
                    const BroadcastDecision dec = bank.clock.force_next_custom(
                        g_radio_clock_ms, bank.tracks, bank.selector,
                        g_cfg.shuffle.load(std::memory_order_relaxed));
                    if (dec.play_custom) {
                        start_custom_track_in_slot(s, ctrl.bank_idx, dec.track_idx, dec.seek_ms,
                                                   ctrl.station_hash, sid, true, /*preduck_from_zero=*/true,
                                                   /*resumed_same_track=*/false, now_ms);
                    }
                }
                break;
            }
        }
        g_next_was_down = down;
    }
}

// ---- Script tick (universal world sync, warm retention, EOF continuity, hygiene) --------------

void VISE_CALL on_script_tick(void* /*user_data*/, double /*dt*/)
{
    ActiveTickScope tick_scope;
    if (g_shutting_down.load(std::memory_order_acquire)) return;
    const uint64_t now_ms = GetTickCount64();
    poll_optional_hotkeys(now_ms);

    // 100% zero-overhead pass-through when disabled or library has zero custom tracks.
    if (!g_cfg.enabled.load(std::memory_order_relaxed) || g_total_custom_tracks == 0) {
        if (has_any_allocated_slot()) {
            stop_all_stream_slots(true);
            clear_all_hud_labels(true);
        }
        return;
    }

    // ~60 Hz (16 ms) while any stream is active/warm or in vehicle; ~30 Hz (33 ms) on foot;
    // 50 ms while a loading screen is active to stay negligible on transition frames.
    const uint64_t poll_interval_ms = g_was_loading
        ? 50u
        : ((has_any_allocated_slot() || g_last_player_veh.valid()) ? 16u : 33u);
    if ((now_ms - g_last_poll_ms) < poll_interval_ms) return;
    g_last_poll_ms = now_ms;

    // Periodic 300s changed-only counter summary (survives TerminateProcess exits).
    if (g_last_summary_ms == 0u) {
        g_last_summary_ms = now_ms;
    } else if ((now_ms - g_last_summary_ms) >= 300000u) {
        g_last_summary_ms = now_ms;
        const uint64_t cur_frames  = g_mixer_frames_injected.load(std::memory_order_relaxed);
        const uint64_t cur_muted   = g_mixer_secondary_muted.load(std::memory_order_relaxed);
        const uint64_t cur_wph     = g_mixer_wp_handoffs.load(std::memory_order_relaxed);
        const uint64_t cur_pd_arm  = g_preduck_arms.load(std::memory_order_relaxed);
        const uint64_t cur_pd_blk  = g_preduck_blocks_silenced.load(std::memory_order_relaxed);
        const uint64_t cur_hud     = g_hud_overrides_served.load(std::memory_order_relaxed);
        const uint64_t cur_mix     = g_mix_overrides_applied.load(std::memory_order_relaxed);
        const uint64_t cur_dj      = g_dj_ducks_blocked.load(std::memory_order_relaxed);
        const uint64_t cur_seeks   = g_live_seeks_performed.load(std::memory_order_relaxed);
        const uint64_t cur_warm    = g_warm_resumes.load(std::memory_order_relaxed);
        const uint64_t cur_world   = g_world_streams_started.load(std::memory_order_relaxed);
        if (cur_frames != g_last_sum_frames || cur_muted != g_last_sum_muted ||
            cur_wph != g_last_sum_wp_handoffs || cur_pd_arm != g_last_sum_preduck_arms ||
            cur_pd_blk != g_last_sum_preduck_blocks || cur_hud != g_last_sum_hud ||
            cur_mix != g_last_sum_mix_overrides || cur_dj != g_last_sum_dj_ducks ||
            cur_seeks != g_last_sum_seeks || cur_warm != g_last_sum_warm_resumes ||
            cur_world != g_last_sum_world_streams || g_custom_tracks_started != g_last_sum_tracks) {
            g_last_sum_frames         = cur_frames;
            g_last_sum_muted          = cur_muted;
            g_last_sum_wp_handoffs    = cur_wph;
            g_last_sum_preduck_arms   = cur_pd_arm;
            g_last_sum_preduck_blocks = cur_pd_blk;
            g_last_sum_hud            = cur_hud;
            g_last_sum_mix_overrides  = cur_mix;
            g_last_sum_dj_ducks       = cur_dj;
            g_last_sum_seeks          = cur_seeks;
            g_last_sum_warm_resumes   = cur_warm;
            g_last_sum_world_streams  = cur_world;
            g_last_sum_tracks         = g_custom_tracks_started;
            log_line(VISE_LOG_INFO, false,
                     "periodic summary: tracks=%llu world_streams=%llu warm_resumes=%llu preduck_arms=%llu preduck_blocks=%llu mixer_blocks=%llu secondary_muted=%llu wp_handoffs=%llu hud_overrides=%llu mix_overrides=%llu dj_ducks_blocked=%llu seeks=%llu last_headroom=%+.2fdB",
                     static_cast<unsigned long long>(g_custom_tracks_started),
                     static_cast<unsigned long long>(cur_world),
                     static_cast<unsigned long long>(cur_warm),
                     static_cast<unsigned long long>(cur_pd_arm),
                     static_cast<unsigned long long>(cur_pd_blk),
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

    drain_probed_durations();

    // Rule 4: save-reload, loading screen, protagonist-switch, and cutscene hygiene.
    if (g_loading_settle_until_ms != 0u && now_ms < g_loading_settle_until_ms) {
        return;
    }

    if (invoke_bool_0(kNatIsLoadingScreenActive, true)) {
        if (!g_loading_reset_done) {
            g_audio_suppressed.store(true, std::memory_order_release);
            g_was_audio_suppressed = true;
            g_last_player_veh      = {};
            g_attached_outside_veh = false;
            g_player_station_hash  = 0u;
            g_last_clock_wall_ms   = 0u;
            stop_all_stream_slots(true);
            clear_all_hud_labels(true);
            reset_all_station_clocks();
            g_loading_reset_done = true;
        }
        g_was_loading             = true;
        g_loading_settle_until_ms = 0u;
        return;
    }
    if (g_was_loading) {
        g_was_loading             = false;
        g_loading_settle_until_ms = now_ms + kPostLoadingSettleMs;
        return;
    }
    g_loading_settle_until_ms = 0u;
    g_loading_reset_done      = false;

    if (invoke_bool_0(kNatIsCutscenePlaying, false)) {
        // Keep broadcast clocks & pre-published HUD labels warm across cutscenes/vignettes so
        // returning to gameplay has zero flicker & zero vanilla bleed, while silencing custom audio
        // and clearing all preduck eligibility so Hook 4/5 NEVER churn during cutscenes!
        g_last_clock_wall_ms = 0u;
        warm_retain_all_slots_for_cutscene(now_ms);
        return;
    }

    if (invoke_bool_0(kNatIsPlayerSwitchInProgress, false)) {
        g_audio_suppressed.store(true, std::memory_order_release);
        g_was_audio_suppressed = true;
        g_hud_pool.clear_all_preduck_eligible();
        g_last_player_veh      = {};
        g_attached_outside_veh = false;
        g_player_station_hash  = 0u;
        g_last_clock_wall_ms   = 0u;
        stop_all_stream_slots(true);
        return;
    }

    const int32_t player_idx = invoke_i32_0(kNatGetPlayerIndex, -1);
    if (player_idx < 0 || !invoke_bool_i32(kNatIsPlayerPlaying, player_idx, false)) {
        g_audio_suppressed.store(true, std::memory_order_release);
        g_was_audio_suppressed = true;
        g_last_player_veh      = {};
        g_attached_outside_veh = false;
        g_player_station_hash  = 0u;
        g_last_clock_wall_ms   = 0u;
        stop_all_stream_slots(true);
        clear_all_hud_labels(true);
        return;
    }

    const vise::NativeHandle ped = invoke_handle_0(kNatPlayerPedId);
    if (!ped.valid() || !invoke_bool_handle(kNatDoesEntityExist, ped, false)) {
        g_audio_suppressed.store(true, std::memory_order_release);
        g_was_audio_suppressed = true;
        g_last_player_veh      = {};
        g_attached_outside_veh = false;
        g_player_station_hash  = 0u;
        g_last_clock_wall_ms   = 0u;
        stop_all_stream_slots(true);
        clear_all_hud_labels(true);
        return;
    }

    if ((g_last_player_ped_lo != 0u || g_last_player_ped_hi != 0u) &&
        (ped.lo != g_last_player_ped_lo || ped.hi != g_last_player_ped_hi)) {
        g_last_player_veh      = {};
        g_attached_outside_veh = false;
        g_player_station_hash  = 0u;
        stop_all_stream_slots(true);
    }
    g_last_player_ped_lo = ped.lo;
    g_last_player_ped_hi = ped.hi;

    // Advance pause-safe live broadcast clock (frozen during pause menu; dt clamped <= 250 ms).
    // While paused, suppress pre-duck arming and clear preduck eligibility across all stations.
    const bool game_paused = (invoke_i32_0(kNatGetPauseStateFlags, 0) != 0);
    if (game_paused) {
        g_last_clock_wall_ms = now_ms;
        if (!g_was_audio_suppressed || !g_audio_suppressed.load(std::memory_order_relaxed)) {
            g_audio_suppressed.store(true, std::memory_order_release);
            g_was_audio_suppressed = true;
            g_preduck_table.clear_all();
            g_hud_pool.clear_all_preduck_eligible();
        }
    } else {
        g_audio_suppressed.store(false, std::memory_order_release);
        if (g_was_audio_suppressed) {
            g_was_audio_suppressed = false;
            for (size_t b = 0; b < g_station_banks.size(); ++b) {
                publish_bank_hud_state(b);
            }
        }
        if (g_last_clock_wall_ms == 0u || now_ms < g_last_clock_wall_ms) {
            g_last_clock_wall_ms = now_ms;
        } else {
            const uint64_t dt_ms = (std::min<uint64_t>)(now_ms - g_last_clock_wall_ms, 250u);
            g_radio_clock_ms += dt_ms;
            g_last_clock_wall_ms = now_ms;
        }
    }

    // Track player ped & vehicle (including outside running car speakers on double-tap Y exit).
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

    // 1. Enumerate ALL 24 stations across the entire GTA VI world (player car, player earbuds,
    //    outside running car, NPC cars, boomboxes, world speakers) + live vanilla track IDs.
    const bool retuning = invoke_bool_0(kNatIsRadioRetuning, false);
    const WorldRadioProbe wp = probe_all_world_stations(outside_fallback);
    g_player_station_hash       = wp.player_radio_on ? wp.player_station_hash : 0u;
    g_active_vanilla_song_count = wp.vanilla_song_count;
    for (size_t k = 0; k < wp.vanilla_song_count; ++k) {
        g_active_vanilla_song_hashes[k] = wp.vanilla_song_hashes[k];
    }

    // Build quick bank_idx -> snapshot pointer table (zero heap alloc) and refresh observed
    // music/muted flags BEFORE syncing HUD & pre-duck eligibility so Frame 0 never uses stale flags.
    std::array<const WorldStationSnapshot*, kMaxStationHudSlots> bank_snap{};
    for (size_t i = 0; i < wp.count; ++i) {
        const auto& snap = wp.stations[i];
        if (snap.bank_idx < kMaxStationHudSlots) {
            bank_snap[snap.bank_idx] = &snap;
        }
        if (snap.track_text_id > 1u) {
            g_hud_pool.record_observed(snap.track_text_id);
        }
        if (snap.bank_idx < g_station_banks.size()) {
            auto& bank = g_station_banks[snap.bank_idx];
            bool changed = false;
            const bool is_muted = (snap.muted_byte != 0u);
            if (bank.last_observed_muted != is_muted) {
                bank.last_observed_muted = is_muted;
                changed = true;
            }
            if (snap.has_track) {
                const bool is_music = (snap.track_text_id > 1u);
                if (bank.last_observed_is_music != is_music) {
                    bank.last_observed_is_music = is_music;
                    changed = true;
                }
            }
            if (changed) {
                publish_bank_hud_state(snap.bank_idx);
            }
        }
    }

    // 2. Keep all populated stations' BroadcastClocks & pre-published HUD slots continuously live,
    //    and immediately migrate any leased PRD0 label if a vanilla station transitions onto it!
    sync_all_station_clocks_and_hud(now_ms, /*force_all=*/false);
    if (g_cfg.hud_text_override.load(std::memory_order_relaxed) && g_nat_set_text_label != 0u &&
        g_active_vanilla_song_count > 0u) {
        (void)g_hud_pool.evict_vanilla_collisions(
            g_active_vanilla_song_hashes.data(),
            g_active_vanilla_song_count,
            [](uint32_t h, const std::string& t) { return set_vise_text_label(h, t); },
            [](uint32_t h) { clear_vise_text_label(h); });
    }

    const bool shuffle    = g_cfg.shuffle.load(std::memory_order_relaxed);
    const bool replace_dj = g_cfg.replace_dj_chatter.load(std::memory_order_relaxed);

    // 3. Reconcile ALL currently allocated pool slots (0..kMaxActiveStreams-1).
    for (size_t s = 0; s < kMaxActiveStreams; ++s) {
        auto& ctrl = g_ctrl_slots[s];
        if (!ctrl.allocated) continue;
        if (ctrl.bank_idx >= g_station_banks.size()) {
            release_stream_slot(s);
            continue;
        }

        StationBank& bank = g_station_banks[ctrl.bank_idx];
        const WorldStationSnapshot* snap = bank_snap[ctrl.bank_idx];

        // Backfill exact duration from decoder if this track started before background probe reached it.
        if (ctrl.track_idx < bank.tracks.size() && bank.tracks[ctrl.track_idx].duration_ms == 0u) {
            const uint64_t opened_dur = g_streamer.last_opened_duration_ms(s, ctrl.playing_gen);
            if (opened_dur > 0u) {
                bank.tracks[ctrl.track_idx].duration_ms = opened_dur;
                bank.clock.update_active_duration(ctrl.track_idx, opened_dur);
            }
        }

        // Sync broadcast clock if VBR/FLAC seek fell back to 0:00 (or landed keyframe) so clock never drifts.
        uint64_t fallback_pos_ms = 0u;
        if (g_streamer.consume_seek_fallback(s, ctrl.playing_gen, fallback_pos_ms)) {
            bank.clock.sync_active_position(g_radio_clock_ms, ctrl.track_idx, fallback_pos_ms);
        }

        // 3a. Decoder error quarantine -> roll cleanly to next healthy custom track.
        if (g_streamer.error_generation(s) == ctrl.playing_gen) {
            std::string failed_name = "<unknown>";
            if (ctrl.track_idx < bank.tracks.size()) {
                bank.tracks[ctrl.track_idx].failed = true;
                failed_name = bank.tracks[ctrl.track_idx].filename_utf8;
            }
            log_line(VISE_LOG_WARN, true,
                     "[slot %zu] quarantining unreadable track '%s' (gen=%llu)",
                     s, failed_name.c_str(), static_cast<unsigned long long>(ctrl.playing_gen));
            const BroadcastDecision dec = bank.clock.force_next_custom(
                g_radio_clock_ms, bank.tracks, bank.selector, shuffle);
            if (dec.play_custom && snap && snap->is_audible) {
                start_custom_track_in_slot(s, ctrl.bank_idx, dec.track_idx, dec.seek_ms,
                                           snap->station_hash, snap->sound_id, snap->is_player_slot,
                                           /*preduck_from_zero=*/true, /*resumed_same_track=*/false, now_ms);
            } else {
                release_stream_slot(s);
                if (snap) {
                    bank.last_track_sound_hash = snap->track_sound_hash;
                    bank.last_track_text_id    = snap->track_text_id;
                }
            }
            continue;
        }

        // 3b. Natural EOF check BEFORE sound_id == 0xFFFFu grace wait so EOF NEVER stalls during
        //     parked cars, idle cameras, cinematic auto-drive, or brief fades!
        if (!ctrl.is_warm_retained && g_streamer.eof_generation(s) == ctrl.playing_gen) {
            if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
                log_line(VISE_LOG_DEBUG, false, "[slot %zu] custom track EOF (gen=%llu sound_id=%u)",
                         s, static_cast<unsigned long long>(ctrl.playing_gen),
                         snap ? static_cast<unsigned>(snap->sound_id) : 0xFFFFu);
            }
            const BroadcastDecision dec = bank.clock.advance_next_slot(
                g_radio_clock_ms,
                bank.tracks,
                bank.selector,
                shuffle,
                is_always_custom_station(bank),
                [&]() { return should_inject_custom_track(bank); });

            if (dec.play_custom && snap && snap->is_audible) {
                start_custom_track_in_slot(s, ctrl.bank_idx, dec.track_idx, dec.seek_ms,
                                           snap->station_hash, snap->sound_id, snap->is_player_slot,
                                           /*preduck_from_zero=*/true, /*resumed_same_track=*/false, now_ms);
            } else if (dec.play_custom) {
                // Station went briefly inaudible right at EOF; keep HUD & clock updated and release slot.
                publish_bank_hud_state(ctrl.bank_idx);
                release_stream_slot(s);
            } else {
                // Rolled vanilla -> smoothly fade live vanilla wave player back up over FadeMs (0 ms dead air!).
                const bool was_player = ctrl.is_player_priority;
                bank.clock.mark_vanilla_on_air(g_radio_clock_ms);
                bank.was_audible_vanilla = (snap && snap->is_audible);
                if (snap) {
                    bank.last_track_sound_hash = snap->track_sound_hash;
                    bank.last_track_text_id    = snap->track_text_id;
                }
                release_stream_slot(s);
                if (was_player && g_cfg.advance_vanilla_on_end.load(std::memory_order_relaxed)) {
                    invoke_void_0(kNatSkipRadioForward);
                }
            }
            continue;
        }

        // 3c. Audibility & Warm Stream Retention (survives gas station repairs, brief car exits, retunes!).
        const bool audible_now = (snap != nullptr && snap->is_audible);
        if (!audible_now || (retuning && ctrl.is_player_priority && snap && !snap->is_player_slot)) {
            if (!ctrl.is_warm_retained) {
                const uint16_t old_sid = g_audio_slots[s].sound_id.load(std::memory_order_relaxed);
                ctrl.is_warm_retained = true;
                ctrl.warm_since_ms    = now_ms;
                ctrl.warm_clock_ms    = g_radio_clock_ms;
                // Mark audio slot Inactive & clear sound_id while keeping decoded buffer/decoder
                // warm in RAM so freed/background audSyncIds are NEVER silenced or churned!
                g_audio_slots[s].state.store(static_cast<uint8_t>(StreamSlotState::Inactive), std::memory_order_release);
                g_audio_slots[s].sound_id.store(0xFFFFu, std::memory_order_release);
                if (old_sid != 0xFFFFu) {
                    g_preduck_table.disarm_sound_id(old_sid);
                }
                publish_bank_hud_state(ctrl.bank_idx);
            } else if ((now_ms - ctrl.warm_since_ms) > kWarmRetainMs) {
                if (!ctrl.is_player_priority) {
                    bank.last_world_release_ms = now_ms;
                }
                release_stream_slot(s);
            }
            continue;
        }

        // Station IS audible right now!
        ctrl.last_audible_ms = now_ms;
        if (ctrl.is_player_priority != snap->is_player_slot) {
            ctrl.is_player_priority = snap->is_player_slot;
            g_streamer.set_slot_priority(s, snap->is_player_slot);
        }

        // 3d. Warm resume (car repair finished, quick re-entry, brief retune bounce)!
        // Covers the ENTIRE kWarmRetainMs window (4500ms) with zero cold-reopen cliff and zero clock lag:
        //   - Path 1: O(1) wait-free ring-buffer skip-ahead when drift fits inside buffered frames (~1.0s).
        //   - Path 2: In-place warm decoder seek (reuses open file/codec MFT) for 1.0s..4.5s drift.
        //   - Path 3: Unknown-duration in-buffer resume with shift_slot_start_ms (zero clock lag).
        if (ctrl.is_warm_retained) {
            ctrl.is_warm_retained = false;
            const BroadcastDecision dec = bank.clock.resolve_at(
                g_radio_clock_ms,
                bank.tracks,
                bank.selector,
                shuffle,
                is_always_custom_station(bank),
                [&]() { return should_inject_custom_track(bank); });

            if (!dec.play_custom) {
                bank.was_audible_vanilla   = true;
                bank.last_track_sound_hash = snap->track_sound_hash;
                bank.last_track_text_id    = snap->track_text_id;
                release_stream_slot(s);
                continue;
            }

            const uint64_t drift_ms = (g_radio_clock_ms >= ctrl.warm_clock_ms)
                ? (g_radio_clock_ms - ctrl.warm_clock_ms)
                : 0u;
            const bool same_warm_track =
                dec.resumed_same_track &&
                dec.track_idx == ctrl.track_idx &&
                drift_ms <= kWarmInstantDriftMs &&
                snap->sound_id != 0xFFFFu;

            if (same_warm_track) {
                const uint64_t drift_frames_u64 = (drift_ms * kRadioSampleRate) / 1000u;
                const uint32_t avail_frames     = g_streamer.buffered_frames(s, ctrl.playing_gen);
                const bool fits_in_ring =
                    (drift_frames_u64 <= 0xFFFFFFFFull) &&
                    (avail_frames >= static_cast<uint32_t>(drift_frames_u64) + kMixerFrameSize);

                if (fits_in_ring) {
                    if (drift_frames_u64 > 0u) {
                        g_streamer.skip_buffered_frames(s, ctrl.playing_gen, static_cast<uint32_t>(drift_frames_u64));
                    }
                    g_streamer.set_slot_priority(s, snap->is_player_slot);
                    g_audio_slots[s].preduck_from_zero.store(1u, std::memory_order_relaxed);
                    g_audio_slots[s].sound_id.store(snap->sound_id, std::memory_order_release);
                    g_audio_slots[s].state.store(static_cast<uint8_t>(StreamSlotState::ActiveCustom), std::memory_order_release);
                    g_preduck_table.disarm_sound_id(snap->sound_id);
                    ctrl.pending_next_custom       = false;
                    ctrl.sound_id_missing_since_ms = 0u;
                    publish_bank_hud_state(ctrl.bank_idx);
                    g_warm_resumes.fetch_add(1u, std::memory_order_relaxed);
                    log_line(VISE_LOG_INFO, false,
                             "[slot %zu] instant warm resume on %s (drift=%llums skipped=%llufr sound_id=%u pd=%llu/%llu hud_hits=%llu mix=%llu)",
                             s, bank.display_name.c_str(),
                             static_cast<unsigned long long>(drift_ms),
                             static_cast<unsigned long long>(drift_frames_u64),
                             static_cast<unsigned>(snap->sound_id),
                             static_cast<unsigned long long>(g_preduck_arms.load(std::memory_order_relaxed)),
                             static_cast<unsigned long long>(g_preduck_blocks_silenced.load(std::memory_order_relaxed)),
                             static_cast<unsigned long long>(g_hud_overrides_served.load(std::memory_order_relaxed)),
                             static_cast<unsigned long long>(g_mixer_frames_injected.load(std::memory_order_relaxed)));
                } else if (dec.seek_ms > 0u && ctrl.track_idx < bank.tracks.size()) {
                    const TrackEntry& tr = bank.tracks[ctrl.track_idx];
                    const uint64_t old_gen = ctrl.playing_gen;
                    const uint64_t new_gen = ++g_next_gen;
                    ctrl.playing_gen               = new_gen;
                    ctrl.pending_next_custom       = false;
                    ctrl.sound_id_missing_since_ms = 0u;
                    g_audio_slots[s].track_gain_db.store(tr.gain_db, std::memory_order_relaxed);
                    g_audio_slots[s].preduck_from_zero.store(1u, std::memory_order_relaxed);
                    g_audio_slots[s].station_hash.store(snap->station_hash, std::memory_order_relaxed);
                    g_audio_slots[s].sound_id.store(snap->sound_id, std::memory_order_release);
                    g_audio_slots[s].active_gen.store(new_gen, std::memory_order_release);
                    g_audio_slots[s].state.store(static_cast<uint8_t>(StreamSlotState::ActiveCustom), std::memory_order_release);
                    g_preduck_table.disarm_sound_id(snap->sound_id);
                    publish_bank_hud_state(ctrl.bank_idx);
                    g_streamer.request_warm_seek(s, tr.full_path, old_gen, new_gen, dec.seek_ms, snap->is_player_slot);
                    g_warm_resumes.fetch_add(1u, std::memory_order_relaxed);
                    log_line(VISE_LOG_INFO, false,
                             "[slot %zu] warm in-place seek resume on %s (drift=%llums seek=%llums sound_id=%u gen=%llu)",
                             s, bank.display_name.c_str(),
                             static_cast<unsigned long long>(drift_ms),
                             static_cast<unsigned long long>(dec.seek_ms),
                             static_cast<unsigned>(snap->sound_id),
                             static_cast<unsigned long long>(new_gen));
                } else if (avail_frames >= kMixerFrameSize) {
                    // Unknown-duration track: resume from existing buffer and shift clock start to avoid drift.
                    bank.clock.shift_slot_start_ms(drift_ms);
                    g_streamer.set_slot_priority(s, snap->is_player_slot);
                    g_audio_slots[s].preduck_from_zero.store(1u, std::memory_order_relaxed);
                    g_audio_slots[s].sound_id.store(snap->sound_id, std::memory_order_release);
                    g_audio_slots[s].state.store(static_cast<uint8_t>(StreamSlotState::ActiveCustom), std::memory_order_release);
                    g_preduck_table.disarm_sound_id(snap->sound_id);
                    ctrl.pending_next_custom       = false;
                    ctrl.sound_id_missing_since_ms = 0u;
                    publish_bank_hud_state(ctrl.bank_idx);
                    g_warm_resumes.fetch_add(1u, std::memory_order_relaxed);
                } else {
                    start_custom_track_in_slot(s, ctrl.bank_idx, dec.track_idx, dec.seek_ms,
                                               snap->station_hash, snap->sound_id, snap->is_player_slot,
                                               /*preduck_from_zero=*/true, dec.resumed_same_track, now_ms);
                }
            } else {
                start_custom_track_in_slot(s, ctrl.bank_idx, dec.track_idx, dec.seek_ms,
                                           snap->station_hash, snap->sound_id, snap->is_player_slot,
                                           /*preduck_from_zero=*/true, dec.resumed_same_track, now_ms);
            }
            continue;
        }

        // 3e. Handle transient sound_id == 0xFFFFu gap on an active stream.
        if (snap->sound_id == 0xFFFFu) {
            if (ctrl.sound_id_missing_since_ms == 0u) {
                ctrl.sound_id_missing_since_ms = now_ms;
            }
            if ((now_ms - ctrl.sound_id_missing_since_ms) > kSoundIdGraceMs) {
                log_line(VISE_LOG_WARN, false,
                         "[slot %zu] radio sound_id stayed invalid for >%llums on %s — releasing slot",
                         s, static_cast<unsigned long long>(kSoundIdGraceMs), bank.display_name.c_str());
                release_stream_slot(s);
            }
            continue;
        }
        ctrl.sound_id_missing_since_ms = 0u;

        // 3f. Promote pending_next_custom (or PreDuckOnly) now that sound_id is valid!
        if (ctrl.pending_next_custom ||
            g_audio_slots[s].state.load(std::memory_order_relaxed) == static_cast<uint8_t>(StreamSlotState::PreDuckOnly)) {
            ctrl.pending_next_custom = false;
            g_audio_slots[s].preduck_from_zero.store(1u, std::memory_order_relaxed);
            g_audio_slots[s].sound_id.store(snap->sound_id, std::memory_order_release);
            g_audio_slots[s].state.store(static_cast<uint8_t>(StreamSlotState::ActiveCustom), std::memory_order_release);
            g_preduck_table.disarm_sound_id(snap->sound_id);
            publish_bank_hud_state(ctrl.bank_idx);
            continue;
        }

        // 3g. Follow mid-song vanilla sound_id handoff seamlessly on the same station.
        const uint16_t prev_sid = g_audio_slots[s].sound_id.load(std::memory_order_acquire);
        if (prev_sid != snap->sound_id) {
            g_audio_slots[s].sound_id.store(snap->sound_id, std::memory_order_release);
            g_preduck_table.disarm_sound_id(snap->sound_id);
            g_sound_id_handoffs.fetch_add(1u, std::memory_order_relaxed);
            log_line(VISE_LOG_INFO, false,
                     "[slot %zu] mid-song vanilla sound_id handoff on %s: %u -> %u (track_vol=%+.2fdB last_headroom=%+.2fdB)",
                     s, bank.display_name.c_str(),
                     static_cast<unsigned>(prev_sid),
                     static_cast<unsigned>(snap->sound_id),
                     snap->track_mix_vol_db,
                     g_debug_last_headroom_db.load(std::memory_order_relaxed));
        }
    }

    // 4. Attach newly audible populated stations (Player car/earbuds FIRST, then NPC cars/boomboxes/world speakers!).
    std::array<size_t, kMaxStationHudSlots> order{};
    size_t order_count = 0u;
    for (size_t i = 0; i < wp.count; ++i) {
        if (wp.stations[i].is_audible && wp.stations[i].is_player_slot) {
            order[order_count++] = i;
        }
    }
    for (size_t i = 0; i < wp.count; ++i) {
        if (wp.stations[i].is_audible && !wp.stations[i].is_player_slot) {
            order[order_count++] = i;
        }
    }

    // Mark non-audible stations so returning to them knows it's a fresh tune, and track
    // world-station audibility onset for passing-NPC cold-reopen debouncing.
    for (size_t b = 0; b < g_station_banks.size(); ++b) {
        if (!bank_snap[b] || !bank_snap[b]->is_audible) {
            g_station_banks[b].was_audible_vanilla    = false;
            g_station_banks[b].world_audible_since_ms = 0u;
        } else if (!bank_snap[b]->is_player_slot) {
            if (g_station_banks[b].world_audible_since_ms == 0u) {
                g_station_banks[b].world_audible_since_ms = now_ms;
            }
        } else {
            g_station_banks[b].world_audible_since_ms = 0u;
        }
    }

    for (size_t oi = 0; oi < order_count; ++oi) {
        const auto& snap = wp.stations[order[oi]];
        if (snap.bank_idx >= g_station_banks.size()) continue;
        if (find_slot_by_bank(snap.bank_idx) < kMaxActiveStreams) continue; // Already owns a slot

        StationBank& bank = g_station_banks[snap.bank_idx];
        const bool is_music = (snap.track_text_id > 1u);
        const bool allow_slot = bank.is_custom_only || is_music || replace_dj;
        const bool track_changed =
            (snap.track_sound_hash != 0u && snap.track_sound_hash != bank.last_track_sound_hash) ||
            (snap.track_text_id > 1u && snap.track_text_id != bank.last_track_text_id);

        // Passing-NPC debounce & cooldown (NEVER affects player car/earbuds):
        // Prevents brief range-edge traffic flicker or repeated passing NPCs from cold-reopening
        // the same world station 4-5x/min and starving player audio on the decode worker.
        if (!snap.is_player_slot) {
            if (bank.world_audible_since_ms == 0u ||
                (now_ms - bank.world_audible_since_ms) < kWorldAttachDebounceMs) {
                continue;
            }
            if (bank.last_world_release_ms != 0u &&
                (now_ms - bank.last_world_release_ms) < kWorldReopenCooldownMs) {
                continue;
            }
        }

        if (!bank.was_audible_vanilla) {
            // Freshly audible station (player tuned in, entered car, repaired car, or walked near
            // an NPC car / boombox / world speaker): consult live BroadcastClock!
            bank.last_track_sound_hash = snap.track_sound_hash;
            bank.last_track_text_id    = snap.track_text_id;
            const bool already_custom_on_air = bank.clock.state().initialized && bank.clock.state().active_is_custom;

            if (allow_slot && (already_custom_on_air || !bank.clock.state().initialized)) {
                const BroadcastDecision dec = bank.clock.resolve_at(
                    g_radio_clock_ms,
                    bank.tracks,
                    bank.selector,
                    shuffle,
                    is_always_custom_station(bank),
                    [&]() { return should_inject_custom_track(bank); });
                if (dec.play_custom) {
                    const size_t s = allocate_stream_slot(snap.bank_idx, snap.is_player_slot);
                    if (s < kMaxActiveStreams) {
                        start_custom_track_in_slot(s, snap.bank_idx, dec.track_idx, dec.seek_ms,
                                                   snap.station_hash, snap.sound_id, snap.is_player_slot,
                                                   /*preduck_from_zero=*/true, dec.resumed_same_track, now_ms);
                        continue;
                    }
                    // Pool saturated (all kMaxActiveStreams busy): keep clock & HUD aligned with vanilla
                    // and disarm sample-0 pre-ducking so this overflow world station plays vanilla cleanly.
                    bank.clock.mark_vanilla_on_air(g_radio_clock_ms);
                    g_hud_pool.set_station_flags(snap.bank_idx, false, false);
                    g_preduck_table.disarm_station(bank.primary_hash);
                    if (bank.secondary_hash != 0u) g_preduck_table.disarm_station(bank.secondary_hash);
                    if (snap.sound_id != 0xFFFFu) g_preduck_table.disarm_sound_id(snap.sound_id);
                }
            } else if (!allow_slot) {
                // Bug 4(c): Tuned in during vanilla DJ chatter / non-music segment — clear stale
                // on_air_custom so HUD NEVER flashes a wrong custom title over vanilla DJ talk!
                bank.clock.mark_vanilla_on_air(g_radio_clock_ms);
            }
            bank.was_audible_vanilla = true;
            publish_bank_hud_state(snap.bank_idx);
        } else if (track_changed) {
            // Already listening to vanilla on this station and the vanilla song just ended -> roll!
            bank.last_track_sound_hash = snap.track_sound_hash;
            bank.last_track_text_id    = snap.track_text_id;
            if (allow_slot) {
                const BroadcastDecision dec = bank.clock.advance_next_slot(
                    g_radio_clock_ms,
                    bank.tracks,
                    bank.selector,
                    shuffle,
                    is_always_custom_station(bank),
                    [&]() { return should_inject_custom_track(bank); });
                if (dec.play_custom) {
                    const size_t s = allocate_stream_slot(snap.bank_idx, snap.is_player_slot);
                    if (s < kMaxActiveStreams) {
                        // Natural vanilla -> custom transition: gentle 25 ms crossfade (`preduck_from_zero=false`)!
                        bank.was_audible_vanilla = false;
                        start_custom_track_in_slot(s, snap.bank_idx, dec.track_idx, dec.seek_ms,
                                                   snap.station_hash, snap.sound_id, snap.is_player_slot,
                                                   /*preduck_from_zero=*/false, /*resumed_same_track=*/false, now_ms);
                        continue;
                    }
                    // Pool saturated: fall back cleanly to vanilla so clock & HUD never diverge from audio.
                    bank.clock.mark_vanilla_on_air(g_radio_clock_ms);
                    g_hud_pool.set_station_flags(snap.bank_idx, false, false);
                    g_preduck_table.disarm_station(bank.primary_hash);
                    if (bank.secondary_hash != 0u) g_preduck_table.disarm_station(bank.secondary_hash);
                    if (snap.sound_id != 0xFFFFu) g_preduck_table.disarm_sound_id(snap.sound_id);
                }
            } else {
                bank.clock.mark_vanilla_on_air(g_radio_clock_ms);
            }
            publish_bank_hud_state(snap.bank_idx);
        }
    }

    // 5. Outside-car speaker attach/detach/re-attach logging — strictly gated to populated custom
    //    stations that are actually audible & playing custom audio (NEVER fires on vanilla stations
    //    or when out of audible range!).
    bool player_station_is_audible_custom = false;
    if (wp.player_radio_on && wp.player_station_hash != 0u) {
        const auto bit = g_hash_to_bank.find(wp.player_station_hash);
        if (bit != g_hash_to_bank.end() && bit->second < g_station_banks.size()) {
            const WorldStationSnapshot* psnap = bank_snap[bit->second];
            if (psnap && psnap->is_audible && is_bank_actively_streaming(bit->second)) {
                player_station_is_audible_custom = true;
            }
        }
    }
    if (wp.player_from_outside_veh) {
        if (player_station_is_audible_custom && !g_attached_outside_veh) {
            g_attached_outside_veh = true;
            log_line(VISE_LOG_INFO, false, "continuing custom radio on vehicle outside 3D speakers (station=0x%08X)",
                     wp.player_station_hash);
        } else if (!player_station_is_audible_custom && g_attached_outside_veh) {
            g_attached_outside_veh = false;
            log_line(VISE_LOG_INFO, false, "detached from vehicle outside speakers (radio off or out of audible range)");
        }
    } else if (g_attached_outside_veh) {
        g_attached_outside_veh = false;
        if (wp.player_radio_on && player_station_is_audible_custom) {
            log_line(VISE_LOG_INFO, false, "re-attached custom radio inside vehicle (station=0x%08X)",
                     wp.player_station_hash);
        } else {
            log_line(VISE_LOG_INFO, false, "detached from vehicle outside speakers (radio off or out of audible range)");
        }
    }
}

// ---- Rollback & clean shutdown ----------------------------------------------------------------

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
    stop_all_stream_slots(/*allow_natives=*/false);

    if (vise_handle_valid(g_tick_handle)) {
        (void)g_host.unregister_tick(g_tick_handle);
        g_tick_handle = {};
    }

    bool all_unregistered = true;
    all_unregistered &= unregister_hook_with_retry("TrackType3::GetDuckingDb",          g_hook_dj_duck);
    all_unregistered &= unregister_hook_with_retry("TrackType1::ApplyTransitionMix",    g_hook_apply_mix);
    all_unregistered &= unregister_hook_with_retry("FindEntityRadioArtistText",         g_hook_artist_text);
    all_unregistered &= unregister_hook_with_retry("FindEntityRadioSongText",           g_hook_song_text);
    all_unregistered &= unregister_hook_with_retry("audWavePlayer::GenerateFrame",      g_hook_generate);

    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    for (int i = 0; i < 150 &&
         (g_hook_in_flight.load(std::memory_order_acquire) != 0u ||
          g_tick_in_flight.load(std::memory_order_acquire) != 0u); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    g_streamer.shutdown();

    const bool drained = (g_hook_in_flight.load(std::memory_order_acquire) == 0u &&
                          g_tick_in_flight.load(std::memory_order_acquire) == 0u);
    // Per vise.h:332, g_orig_* trampolines remain callable for process lifetime; NEVER null them
    // if ANY hook failed to unregister so still-attached detours always forward safely to vanilla.
    if (all_unregistered && drained) {
        std::atomic_ref<WavePlayerGenerateFn>(g_orig_generate).store(nullptr, std::memory_order_release);
        std::atomic_ref<FindEntityRadioTextFn>(g_orig_song_text).store(nullptr, std::memory_order_release);
        std::atomic_ref<FindEntityRadioTextFn>(g_orig_artist_text).store(nullptr, std::memory_order_release);
        std::atomic_ref<RadioTrackApplyMixFn>(g_orig_apply_mix).store(nullptr, std::memory_order_release);
        std::atomic_ref<Track3GetDuckingDbFn>(g_orig_dj_duck).store(nullptr, std::memory_order_release);
        g_nat_set_text_label    = 0u;
        g_nat_clear_text_label  = 0u;
        g_get_player_radio_slot    = nullptr;
        g_resolve_entity_handle    = nullptr;
        g_get_entity_radio_slot    = nullptr;
        g_get_entity_radio_station = nullptr;
        g_get_current_track        = nullptr;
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
        g_total_custom_tracks  = 0;
        g_library_epoch        = 0u;
        g_radio_clock_ms       = 0u;
        g_last_clock_wall_ms   = 0u;
        g_clocks_preseeded     = false;
        g_was_audio_suppressed = false;
        g_audio_suppressed.store(false, std::memory_order_release);
        g_active_vanilla_song_count = 0u;
        g_hud_pool.reset_all();
        g_preduck_table.clear_all();
        g_prev_veh_lo.store(0u, std::memory_order_release);
        g_prev_veh_hi.store(0u, std::memory_order_release);
        g_last_player_ped_lo   = 0u;
        g_last_player_ped_hi   = 0u;
        g_last_player_veh      = {};
        g_attached_outside_veh = false;
        g_player_station_hash  = 0u;
        g_last_poll_ms         = 0u;
        g_was_loading          = false;
        g_loading_reset_done   = false;
        g_loading_settle_until_ms = 0u;
        for (auto& p : g_pacers) p.reset_all();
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
    open_log_file(dir + L"CustomRadio.log");
    log_line(VISE_LOG_INFO, true, "CustomRadio v%s initializing (VISE ABI %u.%u, pool=%zu streams)",
             kPluginVersion,
             static_cast<unsigned>(host->abi_major),
             static_cast<unsigned>(host->abi_minor),
             kMaxActiveStreams);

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
        img.image_size < kExpectedImageSize ||
        img.image_size > kMaxExpectedImageSize ||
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

    // Verify all 1.0.2.1 hook & helper prologues + vtables before installing a single hook.
    if (!verify_vtable_slots() ||
        !verify_signature("audWavePlayer::GenerateFrame",          kRvaWavePlayerGenerate,        kSigWavePlayerGenerate) ||
        !verify_signature("FindEntityRadioSongText",               kRvaFindEntityRadioSongText,   kSigFindEntityRadioSongText) ||
        !verify_signature("FindEntityRadioArtistText",             kRvaFindEntityRadioArtistText, kSigFindEntityRadioArtistText) ||
        !verify_signature("TrackType1::ApplyTransitionMixParams",  kRvaTrack1ApplyMix,            kSigTrack1ApplyMix) ||
        !verify_signature("TrackType3::GetDuckingDb",              kRvaTrack3GetDuckingDb,        kSigTrack3GetDuckingDb) ||
        !verify_signature("GetPlayerRadioSlot",                    kRvaGetPlayerRadioSlot,        kSigGetPlayerRadioSlot) ||
        !verify_signature("ResolveEntityHandle",                   kRvaResolveEntityHandle,       kSigResolveEntityHandle) ||
        !verify_signature("GetEntityRadioSlot",                    kRvaGetEntityRadioSlot,        kSigGetEntityRadioSlot) ||
        !verify_signature("GetEntityRadioStation",                 kRvaGetEntityRadioStation,     kSigGetEntityRadioStation) ||
        !verify_signature("GetCurrentTrack_Tramp",                 kRvaGetCurrentTrack,           kSigGetCurrentTrackTramp) ||
        !verify_signature("GetCurrentTrack_Body",                  kRvaGetCurrentTrackBody,       kSigGetCurrentTrackBody) ||
        !verify_signature("GetTrackTextId",                        kRvaGetTrackTextId,            kSigGetTrackTextId) ||
        !verify_audio_lock_signature() ||
        !verify_signature("AudioScriptUnlock",                     kRvaAudioUnlock,               kSigAudioUnlock) ||
        !verify_signature("GetStationByIndex",                     kRvaGetStationByIndex,         kSigGetStationByIndex) ||
        !verify_signature("GetStationIndexByHash",                 kRvaGetStationIndexByH,        kSigGetStationIndexByHash) ||
        !verify_signature("IsStreamSlotActive",                    kRvaIsStreamSlotActive,        kSigIsStreamSlotActive) ||
        !verify_signature("GenerateFrameReadMix",                  kRvaGenerateFrameReadMix,      kSigGenerateFrameReadMix) ||
        !verify_signature("MixBuffersIncFrame",                    kRvaMixBuffersIncFrame,        kSigMixBuffersIncFrame)) {
        return VISE_OK;
    }

    uint64_t nat_set = 0u, nat_clr = 0u;
    if (api.resolve_native_name("VISE::_SET_TEXT_LABEL", &nat_set) == VISE_OK &&
        api.resolve_native_name("VISE::_CLEAR_TEXT_LABEL", &nat_clr) == VISE_OK) {
        g_nat_set_text_label   = nat_set;
        g_nat_clear_text_label = nat_clr;
    }

    g_get_player_radio_slot    = reinterpret_cast<GetPlayerRadioSlotFn>(g_image_base + kRvaGetPlayerRadioSlot);
    g_resolve_entity_handle    = reinterpret_cast<ResolveEntityHandleFn>(g_image_base + kRvaResolveEntityHandle);
    g_get_entity_radio_slot    = reinterpret_cast<GetEntityRadioSlotFn>(g_image_base + kRvaGetEntityRadioSlot);
    g_get_entity_radio_station = reinterpret_cast<GetEntityRadioStationFn>(g_image_base + kRvaGetEntityRadioStation);
    g_get_current_track        = reinterpret_cast<GetCurrentTrackFn>(g_image_base + kRvaGetCurrentTrack);
    g_get_track_text_id     = reinterpret_cast<GetTrackTextIdFn>(g_image_base + kRvaGetTrackTextId);
    g_audio_lock            = reinterpret_cast<AudioLockFn>(g_image_base + kRvaAudioLock);
    g_audio_unlock          = reinterpret_cast<AudioUnlockFn>(g_image_base + kRvaAudioUnlock);

    for (auto& p : g_pacers) p.reset_all();
    g_preduck_table.clear_all();

    scan_library();

    g_streamer.start([](bool is_warn, const std::string& msg) {
        log_line(is_warn ? VISE_LOG_WARN : VISE_LOG_INFO, is_warn, "[worker] %s", msg.c_str());
    });
    enqueue_library_duration_probes();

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
             "hooked 5/5 custom radio hooks (GenerateFrame=0x00034EB0 #%u, SongText=0x04C0BBD0 #%u, ArtistText=0x04C0BD00 #%u, Track1Mix=0x00E0F930 #%u, Track3DjDuck=0x00B18800 #%u, tick=#%u, vise_text_labels=%s, stations=%zu, tracks=%zu, pool=%zu, zero DX12 hooks)",
             g_hook_generate.id,
             g_hook_song_text.id,
             g_hook_artist_text.id,
             g_hook_apply_mix.id,
             g_hook_dj_duck.id,
             g_tick_handle.id,
             (g_nat_set_text_label != 0u && g_nat_clear_text_label != 0u) ? "ready" : "unavailable",
             g_station_banks.size(),
             g_total_custom_tracks,
             kMaxActiveStreams);
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (g_host.get() != host) return;

    log_line(VISE_LOG_INFO, true,
             "shutting down (tracks=%llu world_streams=%llu warm_resumes=%llu preduck_arms=%llu preduck_blocks=%llu mixer_blocks=%llu secondary_muted=%llu wp_handoffs=%llu hud_overrides=%llu mix_overrides=%llu dj_ducks_blocked=%llu seeks=%llu last_headroom=%+.2fdB)",
             static_cast<unsigned long long>(g_custom_tracks_started),
             static_cast<unsigned long long>(g_world_streams_started.load()),
             static_cast<unsigned long long>(g_warm_resumes.load()),
             static_cast<unsigned long long>(g_preduck_arms.load()),
             static_cast<unsigned long long>(g_preduck_blocks_silenced.load()),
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
