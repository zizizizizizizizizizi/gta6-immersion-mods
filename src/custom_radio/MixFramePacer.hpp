#pragma once
// MixFramePacer.hpp — Real-time-safe per-mix-tick audio pacer, sticky primary wave-player owner,
// sample-0 pre-ducking (zero vanilla bleed), headroom compensation, and neutral RadioTrackMixParams
// helper for CustomRadio v3.0.0.
//
// Binary-verified GTA VI 1.0.2.1 architecture:
//   - A single streaming radio track (`audStreamingSound` 0x04FFF770) allocates STRICTLY ONE
//     `audWavePlayer*` ([rsi+0x12E]) and attaches ALL child `audEnvironmentSound` emitters
//     (player car, NPC cars, boomboxes, world speakers, player earbuds) tuned to that station
//     to that exact same `wavePlayerId`.
//   - However, `[wp+0x34]` (`WP_SOUND_ID`) is the station-level `audSyncId` (e.g. 19 for
//     Emotion 98.3), which is SHARED simultaneously across:
//       * Outgoing `TrackType1` + Incoming `TrackType1` during vanilla crossfades
//       * Main `TrackType1` [+0x340] + Secondary stem [+0x348]
//       * Music `TrackType1` (music bus +0xB88) + DJ speech `TrackType3` (speech bus +0xE80)
//   - Duplicating custom PCM into concurrent secondary `audWavePlayer*` instances sharing the
//     same `WP_SOUND_ID` causes +6.02 dB crossfade surges and speech-bus EQ/volume jumps!
//
// MixFramePacer v3.0.0 guarantees:
//   1. Sticky `primary_wp_` pointer identity per active station stream: strictly ONE
//      `audWavePlayer*` plays custom PCM; all concurrent secondary wave players on that
//      `WP_SOUND_ID` are cleanly silenced to 0.0f.
//   2. Sample-0 Pre-Ducking (`preduck_from_zero` + `process_preduck_wave` + lock-free
//      `MultiStationPreDuckTable`): ZERO samples of vanilla audio bleed on station switch,
//      car entry, gas station repair, or custom-to-custom chaining, while preserving silky
//      25 ms raised-cosine crossfades on natural vanilla <-> custom transitions.
//   3. Dead `primary_wp_` promotion & mono DJ -> stereo music promotion with zero vanilla burst
//      and a 3 ms anti-click ramp.
//   4. Soft limiting runs at user-gain scale BEFORE post-limiter `WP_HEADROOM` pre-compensation
//      so +6..+12 dB headroom pre-boost is never crushed before `audEnvironmentSound` applies its
//      downstream `min(10^(-headroom_dB/20), 1.25893f)` attenuation.
//
// STRICTLY REAL-TIME SAFE: zero locks, zero heap allocations, zero syscalls, zero exceptions.

#include "RingBuffer.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace custom_radio {

inline float compute_headroom_comp_linear(float native_headroom_db, bool compensate) noexcept
{
    if (!compensate || !std::isfinite(native_headroom_db)) {
        return 1.0f;
    }
    const float clamped_db = std::clamp(native_headroom_db, -2.0f, 12.0f);
    return db_to_linear(clamped_db);
}

// Verified 0x135-byte RadioTrackMixParams layout passed to TrackType1::ApplyTransitionMixParams
// (RVA 0x00E0F930, VT_TrackType1 0x061DA120 slot +0xA8, stored at [track+0x110..+0x244]) and
// TrackType4::ApplyTransitionMixParams (RVA 0x02458530, VT_TrackType4 0x061DA040 slot +0xA8).
#pragma pack(push, 1)
struct RadioTrackMixParams {
    uint8_t  sends[0x100];      // +0x000..+0x0FF: wet/reverb/delay sends (0 = dry)
    float    volume_db;         // +0x100: transition volume offset dB (0.0 = unity)
    float    hpf_cutoff_hz;     // +0x104: HPF cutoff Hz (0.0 = bypass)
    float    hpf_q;             // +0x108: HPF Q (0.71f = 0x3F35C28F)
    uint32_t hpf_type;          // +0x10C: HPF filter type (0)
    float    eq0_freq_hz;       // +0x110: EQ band 0 freq Hz (24000.0f)
    float    eq0_gain_db;       // +0x114: EQ band 0 gain dB (0.0f)
    float    eq0_q;             // +0x118: EQ band 0 Q (0.71f)
    float    eq1_freq_hz;       // +0x11C: EQ band 1 freq Hz (24000.0f)
    float    eq1_gain_db;       // +0x120: EQ band 1 gain dB (0.0f)
    float    eq1_q;             // +0x124: EQ band 1 Q (0.71f)
    float    lpf_cutoff_hz;     // +0x128: LPF cutoff Hz (20000.0f = bypass)
    float    lpf_q;             // +0x12C: LPF Q (0.71f)
    uint32_t lpf_type;          // +0x130: LPF filter type (0)
    uint8_t  active_flag;       // +0x134: active/reset flag (1)
};
#pragma pack(pop)

static_assert(sizeof(RadioTrackMixParams) == 0x135u, "RadioTrackMixParams must be exact 0x135 bytes");
static_assert(offsetof(RadioTrackMixParams, volume_db)     == 0x100u);
static_assert(offsetof(RadioTrackMixParams, hpf_cutoff_hz) == 0x104u);
static_assert(offsetof(RadioTrackMixParams, hpf_q)         == 0x108u);
static_assert(offsetof(RadioTrackMixParams, eq0_freq_hz)   == 0x110u);
static_assert(offsetof(RadioTrackMixParams, eq1_freq_hz)   == 0x11Cu);
static_assert(offsetof(RadioTrackMixParams, lpf_cutoff_hz) == 0x128u);
static_assert(offsetof(RadioTrackMixParams, lpf_type)      == 0x130u);
static_assert(offsetof(RadioTrackMixParams, active_flag)   == 0x134u);

inline constexpr RadioTrackMixParams make_neutral_radio_track_mix_params() noexcept
{
    RadioTrackMixParams p{};
    p.volume_db     = 0.0f;
    p.hpf_cutoff_hz = 0.0f;
    p.hpf_q         = 0.71f;
    p.hpf_type      = 0u;
    p.eq0_freq_hz   = 24000.0f;
    p.eq0_gain_db   = 0.0f;
    p.eq0_q         = 0.71f;
    p.eq1_freq_hz   = 24000.0f;
    p.eq1_gain_db   = 0.0f;
    p.eq1_q         = 0.71f;
    p.lpf_cutoff_hz = 20000.0f;
    p.lpf_q         = 0.71f;
    p.lpf_type      = 0u;
    p.active_flag   = 1u;
    return p;
}

enum class ActiveWaveOutcome : uint8_t {
    PassThroughDucked = 0, // Primary wp waiting for prebuffer/EOF (vanilla ducked to 0.0)
    PrimaryMixed      = 1, // Primary wp mixed custom PCM
    SecondaryMuted    = 2, // Concurrent overlapping wp (crossfade/DJ/stem) silenced to 0.0
    PrimaryPromoted   = 3, // Handed off cleanly from dead/mono primary wp to new wp + mixed
};

// Lock-free audio-thread Sample-0 Pre-Duck Table (v3.0.0):
// When Hook 4 (TrackType1::ApplyTransitionMixParams) or script tick observes a streaming
// `sound_id` belonging to a station whose live BroadcastClock is currently on a custom song,
// it arms `(sound_id, station_hash)` BEFORE `GenerateFrame` emits sample #0.
// Auto-expires fail-closed after `max_frames` (~150 mix ticks = ~800 ms) so NO vanilla station
// can ever remain muted if a stream fails to open or script tick pauses.
class MultiStationPreDuckTable {
public:
    static constexpr size_t   kCapacity        = 8u;
    static constexpr uint32_t kDefaultMaxTicks = 150u; // ~800 ms at 187.5 Hz (256 samples @ 48 kHz)

    void clear_all() noexcept
    {
        for (auto& e : entries_) {
            e.sound_id.store(0xFFFFu, std::memory_order_release);
            e.station_hash.store(0u, std::memory_order_relaxed);
            e.armed_frame.store(0u, std::memory_order_relaxed);
            e.has_frame.store(0u, std::memory_order_relaxed);
        }
        any_armed_.store(false, std::memory_order_release);
    }

    // Returns true if a new sound_id entry was armed (or station_hash changed); false if already armed.
    bool arm(uint16_t sound_id, uint32_t station_hash, uint32_t mix_frame, bool has_mix_frame) noexcept
    {
        if (sound_id == 0xFFFFu || station_hash == 0u) return false;

        // First check if already armed for this sound_id -> refresh station_hash only (keep original
        // armed_frame so fail-closed timeout stays strictly bounded!).
        size_t free_idx = kCapacity;
        for (size_t i = 0; i < kCapacity; ++i) {
            const uint16_t cur = entries_[i].sound_id.load(std::memory_order_acquire);
            if (cur == sound_id) {
                const uint32_t prev_hash = entries_[i].station_hash.exchange(station_hash, std::memory_order_acq_rel);
                any_armed_.store(true, std::memory_order_release);
                return prev_hash != station_hash;
            }
            if (cur == 0xFFFFu && free_idx == kCapacity) {
                free_idx = i;
            }
        }
        if (free_idx == kCapacity) {
            // Ring overwrite oldest slot if saturated (8 concurrent brand-new stations is impossible in GTA VI).
            free_idx = next_evict_.fetch_add(1u, std::memory_order_relaxed) % kCapacity;
        }
        entries_[free_idx].station_hash.store(station_hash, std::memory_order_relaxed);
        entries_[free_idx].armed_frame.store(mix_frame, std::memory_order_relaxed);
        entries_[free_idx].has_frame.store(has_mix_frame ? 1u : 0u, std::memory_order_relaxed);
        entries_[free_idx].sound_id.store(sound_id, std::memory_order_release);
        any_armed_.store(true, std::memory_order_release);
        return true;
    }

    void disarm_sound_id(uint16_t sound_id) noexcept
    {
        if (sound_id == 0xFFFFu) return;
        bool still_any = false;
        for (auto& e : entries_) {
            const uint16_t cur = e.sound_id.load(std::memory_order_acquire);
            if (cur == sound_id) {
                e.sound_id.store(0xFFFFu, std::memory_order_release);
                e.station_hash.store(0u, std::memory_order_relaxed);
            } else if (cur != 0xFFFFu) {
                still_any = true;
            }
        }
        any_armed_.store(still_any, std::memory_order_release);
    }

    void disarm_station(uint32_t station_hash) noexcept
    {
        if (station_hash == 0u) return;
        bool still_any = false;
        for (auto& e : entries_) {
            const uint16_t cur = e.sound_id.load(std::memory_order_acquire);
            if (cur != 0xFFFFu && e.station_hash.load(std::memory_order_relaxed) == station_hash) {
                e.sound_id.store(0xFFFFu, std::memory_order_release);
                e.station_hash.store(0u, std::memory_order_relaxed);
            } else if (cur != 0xFFFFu) {
                still_any = true;
            }
        }
        any_armed_.store(still_any, std::memory_order_release);
    }

    bool has_any() const noexcept
    {
        return any_armed_.load(std::memory_order_acquire);
    }

    // Wait-free real-time audio thread check. Auto-expires entries older than `max_ticks` and
    // returns the armed station_hash so callers can cross-check live preduck eligibility.
    bool should_preduck_station(uint16_t sound_id,
                                uint32_t mix_frame,
                                bool has_mix_frame,
                                uint32_t& out_station_hash,
                                uint32_t max_ticks = kDefaultMaxTicks) noexcept
    {
        out_station_hash = 0u;
        if (sound_id == 0xFFFFu || !any_armed_.load(std::memory_order_acquire)) {
            return false;
        }
        for (auto& e : entries_) {
            if (e.sound_id.load(std::memory_order_acquire) == sound_id) {
                if (has_mix_frame && e.has_frame.load(std::memory_order_relaxed) != 0u) {
                    const uint32_t start = e.armed_frame.load(std::memory_order_relaxed);
                    if (static_cast<uint32_t>(mix_frame - start) > max_ticks) {
                        e.sound_id.store(0xFFFFu, std::memory_order_release);
                        e.station_hash.store(0u, std::memory_order_relaxed);
                        bool still_any = false;
                        for (const auto& other : entries_) {
                            if (other.sound_id.load(std::memory_order_acquire) != 0xFFFFu) {
                                still_any = true;
                                break;
                            }
                        }
                        if (!still_any) {
                            any_armed_.store(false, std::memory_order_release);
                        }
                        return false;
                    }
                }
                out_station_hash = e.station_hash.load(std::memory_order_acquire);
                return true;
            }
        }
        return false;
    }

    // Wait-free real-time audio thread check. Auto-expires entries older than `max_ticks`.
    bool should_preduck(uint16_t sound_id,
                        uint32_t mix_frame,
                        bool has_mix_frame,
                        uint32_t max_ticks = kDefaultMaxTicks) noexcept
    {
        uint32_t st_hash = 0u;
        return should_preduck_station(sound_id, mix_frame, has_mix_frame, st_hash, max_ticks);
    }

private:
    struct Entry {
        std::atomic<uint16_t> sound_id{0xFFFFu};
        std::atomic<uint32_t> station_hash{0u};
        std::atomic<uint32_t> armed_frame{0u};
        std::atomic<uint8_t>  has_frame{0u};
    };

    std::array<Entry, kCapacity> entries_{};
    std::atomic<bool>            any_armed_{false};
    std::atomic<uint32_t>        next_evict_{0u};
};

class MixFramePacer {
public:
    void reset_all() noexcept
    {
        fade_custom_.reset(0.0f);
        vanilla_duck_.reset(1.0f);
        release_env_.reset(1.0f);

        last_gen_             = 0u;
        last_sid_             = 0xFFFFu;
        release_sid_          = 0xFFFFu;
        preducked_sid_        = 0xFFFFu;
        had_audio_            = false;
        recovering_           = false;

        primary_wp_           = 0u;
        primary_num_ch_       = 0u;
        primary_last_frame_   = 0u;
        primary_has_frame_    = false;
        fallback_miss_count_  = 0u;

        cache_valid_          = false;
        cache_mix_frame_      = 0u;
        cache_gen_            = 0u;
        cache_got_            = 0u;
        cache_hit_eof_        = false;

        rel_cache_valid_      = false;
        rel_cache_mix_frame_  = 0u;
        rel_last_seen_frame_  = 0u;
        rel_has_seen_frame_   = false;
    }

    // Sample-0 Pre-Duck path (used while a custom stream is opening/seeking or warm-retained):
    // Zeroes vanilla audio completely from sample #0 and latches `preducked_sid_` so the
    // subsequent ActiveCustom transition fades custom audio IN from 0.0 with ZERO vanilla burst!
    void process_preduck_wave(uint16_t sound_id, float* ch0, float* ch1) noexcept
    {
        preducked_sid_      = sound_id;
        release_sid_        = 0xFFFFu;
        rel_cache_valid_    = false;
        rel_has_seen_frame_ = false;
        vanilla_duck_.reset(0.0f);
        fade_custom_.reset(0.0f);
        if (ch0) {
            for (uint32_t i = 0u; i < kMixerFrameSize; ++i) {
                ch0[i] = 0.0f;
                if (ch1) ch1[i] = 0.0f;
            }
        }
    }

    // Active custom playback path for a single audWavePlayer::GenerateFrame callback.
    // PopFn signature: uint32_t(float* out_l, float* out_r, uint32_t frames, uint64_t gen, bool& out_eof)
    template <typename PopFn>
    ActiveWaveOutcome process_active_wave(uintptr_t wp_ptr,
                                          uint16_t num_ch,
                                          uint32_t mix_frame,
                                          bool has_mix_frame,
                                          uint64_t cur_gen,
                                          uint16_t sound_id,
                                          uint32_t fade_frames,
                                          float user_gain_lin,
                                          float headroom_comp_lin,
                                          float* ch0,
                                          float* ch1,
                                          PopFn&& pop_fn,
                                          bool preduck_from_zero = false) noexcept
    {
        release_sid_        = 0xFFFFu;
        rel_cache_valid_    = false;
        rel_has_seen_frame_ = false;

        // 1. Sticky primary audWavePlayer* arbitration:
        //    Only ONE wave player per station syncId may output custom PCM; any concurrent
        //    overlapping wave player (crossfade track, DJ talkover, secondary stem) is silenced.
        //    Mono speech-bus wave players (num_ch < 2) are NEVER promoted over a stereo music
        //    wave player (primary_num_ch_ >= 2) on vanilla song->DJ transitions.
        bool promoted = false;
        if (wp_ptr != 0u) {
            if (primary_wp_ == 0u || sound_id != last_sid_) {
                if (cur_gen == last_gen_ && primary_num_ch_ >= 2u && num_ch < 2u) {
                    for (uint32_t i = 0u; i < kMixerFrameSize; ++i) {
                        ch0[i] = 0.0f;
                        if (ch1) ch1[i] = 0.0f;
                    }
                    return ActiveWaveOutcome::SecondaryMuted;
                }
                primary_wp_          = wp_ptr;
                primary_num_ch_      = num_ch;
                primary_last_frame_  = mix_frame;
                primary_has_frame_   = has_mix_frame;
                fallback_miss_count_ = 0u;
            } else if (wp_ptr != primary_wp_) {
                bool primary_alive = false;
                if (has_mix_frame && primary_has_frame_) {
                    primary_alive = (static_cast<uint32_t>(mix_frame - primary_last_frame_) <= 1u);
                } else {
                    primary_alive = (++fallback_miss_count_ < 4u);
                }
                const bool upgrade_mono_to_stereo   = primary_alive && (primary_num_ch_ < 2u) && (num_ch >= 2u);
                const bool downgrade_stereo_to_mono = (primary_num_ch_ >= 2u) && (num_ch < 2u);

                if ((primary_alive && !upgrade_mono_to_stereo) || downgrade_stereo_to_mono) {
                    for (uint32_t i = 0u; i < kMixerFrameSize; ++i) {
                        ch0[i] = 0.0f;
                        if (ch1) ch1[i] = 0.0f;
                    }
                    return ActiveWaveOutcome::SecondaryMuted;
                }

                primary_wp_          = wp_ptr;
                primary_num_ch_      = num_ch;
                primary_last_frame_  = mix_frame;
                primary_has_frame_   = has_mix_frame;
                fallback_miss_count_ = 0u;
                promoted             = true;

                if (had_audio_ || preduck_from_zero || preducked_sid_ == sound_id) {
                    vanilla_duck_.reset(0.0f);
                    fade_custom_.reset(0.0f);
                    fade_custom_.ramp_to(1.0f, 144u);
                } else {
                    vanilla_duck_.reset(1.0f);
                    vanilla_duck_.ramp_to(0.0f, 144u);
                }

                if (upgrade_mono_to_stereo && cache_valid_ && has_mix_frame &&
                    mix_frame == cache_mix_frame_) {
                    for (uint32_t i = 0u; i < kMixerFrameSize; ++i) {
                        ch0[i] = 0.0f;
                        if (ch1) ch1[i] = 0.0f;
                    }
                    return ActiveWaveOutcome::PrimaryPromoted;
                }
            } else {
                primary_last_frame_  = mix_frame;
                primary_has_frame_   = has_mix_frame;
                primary_num_ch_      = num_ch;
                fallback_miss_count_ = 0u;
            }
        }

        // 2. Consume at most ONE 256-sample block per unique mix_frame.
        const bool need_new_block =
            !cache_valid_ ||
            !has_mix_frame ||
            mix_frame != cache_mix_frame_ ||
            cur_gen != cache_gen_;

        if (need_new_block) {
            const bool already_preducked = preduck_from_zero || (preducked_sid_ == sound_id);
            if (cur_gen != last_gen_) {
                const bool same_sid = (sound_id == last_sid_);
                last_gen_   = cur_gen;
                had_audio_  = false;
                recovering_ = false;
                fade_custom_.reset(0.0f);
                fade_custom_.ramp_to(1.0f, fade_frames);
                if (already_preducked) {
                    // Sample-0 zero-bleed start (station tune, car entry, repair, custom->custom chain):
                    // vanilla stays strictly 0.0f from sample #0 while custom smoothly fades in!
                    vanilla_duck_.reset(0.0f);
                } else {
                    if (!same_sid) {
                        vanilla_duck_.reset(1.0f);
                    }
                    vanilla_duck_.ramp_to(0.0f, fade_frames);
                }
            } else if (sound_id != last_sid_) {
                if (had_audio_ || already_preducked) {
                    vanilla_duck_.reset(0.0f);
                } else {
                    constexpr uint32_t kHandoffFrames = 240u; // 5 ms at 48 kHz
                    vanilla_duck_.reset(1.0f);
                    vanilla_duck_.ramp_to(0.0f, kHandoffFrames);
                }
                fade_custom_.reset(0.0f);
                fade_custom_.ramp_to(1.0f, 144u); // 3 ms
            }
            last_sid_      = sound_id;
            preducked_sid_ = 0xFFFFu;

            bool hit_eof = false;
            const uint32_t got = pop_fn(cache_l_, cache_r_, kMixerFrameSize, cur_gen, hit_eof);
            cache_got_       = got;
            cache_hit_eof_   = hit_eof;
            cache_mix_frame_ = mix_frame;
            cache_gen_       = cur_gen;
            cache_valid_     = true;

            if (got == 0u) {
                if (!hit_eof && had_audio_) {
                    recovering_ = true;
                }
                // Wait for prebuffer WITHOUT prematurely burning `fade_custom_` to 1.0 before
                // sample #0 of custom PCM arrives!
                if (!had_audio_) {
                    fade_custom_.reset(0.0f);
                    fade_custom_.ramp_to(1.0f, fade_frames);
                }
                for (uint32_t i = 0u; i < kMixerFrameSize; ++i) {
                    cache_env_custom_[i]  = 0.0f;
                    cache_env_vanilla_[i] = vanilla_duck_.next_sample();
                }
            } else {
                if (recovering_) {
                    recovering_ = false;
                    fade_custom_.reset(0.0f);
                    fade_custom_.ramp_to(1.0f, 240u); // 5 ms anti-click recovery
                }
                had_audio_ = true;
                if (got < kMixerFrameSize && !hit_eof) {
                    recovering_ = true;
                }
                for (uint32_t i = 0u; i < kMixerFrameSize; ++i) {
                    float tail = 1.0f;
                    if (i < got && got < kMixerFrameSize) {
                        tail = 1.0f - (static_cast<float>(i) / static_cast<float>(got));
                    }
                    cache_env_custom_[i]  = fade_custom_.next_sample() * tail;
                    cache_env_vanilla_[i] = vanilla_duck_.next_sample();
                }
            }
        }

        // 3. Mix into primary_wp_'s planar buffers with soft_limit BEFORE headroom pre-comp.
        if (cache_got_ == 0u) {
            for (uint32_t i = 0u; i < kMixerFrameSize; ++i) {
                const float g = cache_env_vanilla_[i];
                ch0[i] *= g;
                if (ch1) ch1[i] *= g;
            }
            return ActiveWaveOutcome::PassThroughDucked;
        }

        for (uint32_t i = 0u; i < kMixerFrameSize; ++i) {
            const float env_v = cache_env_vanilla_[i];
            float sl = 0.0f;
            float sr = 0.0f;
            if (i < cache_got_) {
                const float g_user = user_gain_lin * cache_env_custom_[i];
                sl = soft_limit(cache_l_[i] * g_user) * headroom_comp_lin;
                sr = soft_limit(cache_r_[i] * g_user) * headroom_comp_lin;
            }
            if (ch1) {
                ch0[i] = ch0[i] * env_v + sl;
                ch1[i] = ch1[i] * env_v + sr;
            } else {
                ch0[i] = ch0[i] * env_v + 0.5f * (sl + sr);
            }
        }
        return promoted ? ActiveWaveOutcome::PrimaryPromoted : ActiveWaveOutcome::PrimaryMixed;
    }

    // Inactive pass-through path with smooth per-mix-frame vanilla fade-back on the previously
    // ducked sound_id so EOF/toggle/error stops never hard-pop back to 100% volume.
    bool process_inactive_wave(uint32_t mix_frame,
                               bool has_mix_frame,
                               uint16_t sound_id,
                               uint32_t fade_frames,
                               float* ch0,
                               float* ch1) noexcept
    {
        if (last_sid_ != 0xFFFFu || preducked_sid_ != 0xFFFFu) {
            release_sid_ = (last_sid_ != 0xFFFFu) ? last_sid_ : preducked_sid_;
            release_env_.reset(vanilla_duck_.current());
            release_env_.ramp_to(1.0f, fade_frames);
            last_gen_            = 0u;
            last_sid_            = 0xFFFFu;
            preducked_sid_       = 0xFFFFu;
            primary_wp_          = 0u;
            primary_num_ch_      = 0u;
            primary_has_frame_   = false;
            fallback_miss_count_ = 0u;
            had_audio_           = false;
            recovering_          = false;
            cache_valid_         = false;
            rel_cache_valid_     = false;
            rel_has_seen_frame_  = has_mix_frame;
            rel_last_seen_frame_ = mix_frame;
        }

        if (release_sid_ == 0xFFFFu) {
            return false;
        }

        // Auto-expire stale release_sid if the original sound_id stopped being mixed for >128 ticks (~680 ms).
        if (has_mix_frame && rel_has_seen_frame_) {
            const uint32_t elapsed = mix_frame - rel_last_seen_frame_;
            if (elapsed > 128u) {
                release_sid_        = 0xFFFFu;
                rel_cache_valid_    = false;
                rel_has_seen_frame_ = false;
                return false;
            }
        }

        if (sound_id != release_sid_) {
            return false;
        }

        const bool need_new_rel =
            !rel_cache_valid_ ||
            !has_mix_frame ||
            mix_frame != rel_cache_mix_frame_;

        if (need_new_rel) {
            if (!release_env_.is_ramping()) {
                release_sid_        = 0xFFFFu;
                rel_cache_valid_    = false;
                rel_has_seen_frame_ = false;
                return false;
            }
            for (uint32_t i = 0u; i < kMixerFrameSize; ++i) {
                rel_cache_env_[i] = release_env_.next_sample();
            }
            rel_cache_mix_frame_ = mix_frame;
            rel_cache_valid_     = true;
            rel_last_seen_frame_ = mix_frame;
            rel_has_seen_frame_  = has_mix_frame;
        }

        if (ch0) {
            for (uint32_t i = 0u; i < kMixerFrameSize; ++i) {
                const float g = rel_cache_env_[i];
                ch0[i] *= g;
                if (ch1) ch1[i] *= g;
            }
        }
        return true;
    }

    uint16_t  pending_release_sound_id() const noexcept
    {
        if (last_sid_ != 0xFFFFu) return last_sid_;
        if (preducked_sid_ != 0xFFFFu) return preducked_sid_;
        return release_sid_;
    }
    bool      needs_inactive_work() const noexcept
    {
        return last_sid_ != 0xFFFFu || preducked_sid_ != 0xFFFFu || release_sid_ != 0xFFFFu;
    }
    uint16_t  release_sound_id() const noexcept { return release_sid_; }
    uintptr_t primary_wp() const noexcept       { return primary_wp_; }
    uint32_t  cached_got() const noexcept       { return cache_got_; }
    bool      cached_hit_eof() const noexcept   { return cache_hit_eof_; }

private:
    FadeEnvelope fade_custom_{};
    FadeEnvelope vanilla_duck_{};
    FadeEnvelope release_env_{};

    uint64_t  last_gen_            = 0u;
    uint16_t  last_sid_            = 0xFFFFu;
    uint16_t  release_sid_         = 0xFFFFu;
    uint16_t  preducked_sid_       = 0xFFFFu;
    bool      had_audio_           = false;
    bool      recovering_          = false;

    uintptr_t primary_wp_          = 0u;
    uint16_t  primary_num_ch_      = 0u;
    uint32_t  primary_last_frame_  = 0u;
    bool      primary_has_frame_   = false;
    uint32_t  fallback_miss_count_ = 0u;

    bool      cache_valid_         = false;
    uint32_t  cache_mix_frame_     = 0u;
    uint64_t  cache_gen_           = 0u;
    uint32_t  cache_got_           = 0u;
    bool      cache_hit_eof_       = false;
    float     cache_l_[kMixerFrameSize]{};
    float     cache_r_[kMixerFrameSize]{};
    float     cache_env_custom_[kMixerFrameSize]{};
    float     cache_env_vanilla_[kMixerFrameSize]{};

    bool      rel_cache_valid_     = false;
    uint32_t  rel_cache_mix_frame_ = 0u;
    uint32_t  rel_last_seen_frame_ = 0u;
    bool      rel_has_seen_frame_  = false;
    float     rel_cache_env_[kMixerFrameSize]{};
};

} // namespace custom_radio
