#pragma once
// MixFramePacer.hpp — Real-time-safe per-mix-tick audio pacer, sticky primary wave-player owner,
// headroom compensation, and neutral RadioTrackMixParams helper for CustomRadio v2.2.0.
//
// Binary-verified GTA VI 1.0.2.1 architecture:
//   - A single streaming radio track (`audStreamingSound` 0x04FFF770) allocates STRICTLY ONE
//     `audWavePlayer*` ([rsi+0x12E]) and attaches ALL child `audEnvironmentSound` car/3D
//     speakers to that exact same `wavePlayerId`.
//   - However, `[wp+0x34]` (`WP_SOUND_ID`) is the station-level `audSyncId` (e.g. 19 for
//     Emotion 98.3), which is SHARED simultaneously across:
//       * Outgoing `TrackType1` + Incoming `TrackType1` during vanilla crossfades
//       * Main `TrackType1` [+0x340] + Secondary stem [+0x348]
//       * Music `TrackType1` (music bus +0xB88) + DJ speech `TrackType3` (speech bus +0xE80)
//   - Duplicating custom PCM into concurrent secondary `audWavePlayer*` instances sharing the
//     same `WP_SOUND_ID` causes +6.02 dB crossfade surges and speech-bus EQ/volume jumps!
//
// MixFramePacer v2.2.0 guarantees:
//   1. Sticky `primary_wp_` pointer identity: strictly ONE `audWavePlayer*` plays custom PCM.
//   2. Any concurrent secondary `audWavePlayer*` sharing `WP_SOUND_ID` while `primary_wp_` is
//      still alive (`mix_frame - primary_last_frame_ <= 1`) is cleanly SILENCED (zeroed ch0/ch1),
//      eliminating +6.02 dB crossfade summation, vanilla DJ leakage, and speech-bus timbre shifts.
//      (Special promotion: if we initially attached to a mono DJ wave player `num_ch < 2` and a
//      stereo music wave player `num_ch >= 2` arrives, `primary_wp_` cleanly upgrades to stereo!)
//   3. When `primary_wp_` genuinely dies (`mix_frame - primary_last_frame_ >= 2`, e.g. outgoing
//      vanilla track ended after crossfade), the surviving `audWavePlayer*` atomically becomes the
//      new `primary_wp_` with a 3 ms anti-click ramp and its own exact `WP_HEADROOM` compensation.
//   4. Soft limiting runs at user-gain scale BEFORE post-limiter `WP_HEADROOM` pre-compensation
//      so +6..+12 dB headroom pre-boost is never crushed before `audEnvironmentSound` applies its
//      downstream `min(10^(-headroom_dB/20), 1.25893f)` attenuation.
//
// STRICTLY REAL-TIME SAFE: zero locks, zero heap allocations, zero syscalls, zero exceptions.

#include "RingBuffer.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace custom_radio {

// Exact inverse of audEnvironmentSound::InitVoice (RVA 0x04FFFBA0) + AudioUpdate (0x014814F0):
//   engine_lin = (headroom_db <= 99.0f) ? min(10^(-headroom_db / 20), 1.25893f) : 0.0f
// Because 1.25893f == +2.0 dB ceiling (when headroom_db < -2.0 dB), clamping native_headroom_db
// to [-2.0f, 12.0f] and pre-multiplying by db_to_linear(+clamped) AFTER soft_limit() cancels
// the engine's downstream attenuation to ~0.00 dB without squashing peaks through soft_limit().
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
    PassThroughDucked = 0, // Primary wp waiting for prebuffer/EOF (vanilla ducked)
    PrimaryMixed      = 1, // Primary wp mixed custom PCM
    SecondaryMuted    = 2, // Concurrent overlapping wp (crossfade/DJ/stem) silenced to 0.0
    PrimaryPromoted   = 3, // Handed off cleanly from dead/mono primary wp to new wp + mixed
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
                                          PopFn&& pop_fn) noexcept
    {
        release_sid_        = 0xFFFFu;
        rel_cache_valid_    = false;
        rel_has_seen_frame_ = false;

        // 1. Sticky primary audWavePlayer* arbitration:
        //    Only ONE wave player per station syncId may output custom PCM; any concurrent
        //    overlapping wave player (crossfade track, DJ talkover, secondary stem) is silenced.
        bool promoted = false;
        if (wp_ptr != 0u) {
            if (primary_wp_ == 0u || sound_id != last_sid_) {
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
                    // Fallback when mixer frame counter is unavailable: avoid ping-ponging across
                    // concurrent voices; only treat primary_wp_ as dead after 4 misses in a row.
                    primary_alive = (++fallback_miss_count_ < 4u);
                }
                const bool upgrade_mono_to_stereo = primary_alive && (primary_num_ch_ < 2u) && (num_ch >= 2u);

                if (primary_alive && !upgrade_mono_to_stereo) {
                    // Concurrent secondary voice (crossfade overlap, DJ talkover, or secondary stem):
                    // zero it completely so zero vanilla leaks and zero +6.02 dB summation occurs!
                    for (uint32_t i = 0u; i < kMixerFrameSize; ++i) {
                        ch0[i] = 0.0f;
                        if (ch1) ch1[i] = 0.0f;
                    }
                    return ActiveWaveOutcome::SecondaryMuted;
                }

                // Either primary_wp_ genuinely died (>=2 mix frames silent) OR we upgraded from
                // mono DJ speech to the stereo music wave player: atomically hand off ownership.
                primary_wp_          = wp_ptr;
                primary_num_ch_      = num_ch;
                primary_last_frame_  = mix_frame;
                primary_has_frame_   = has_mix_frame;
                fallback_miss_count_ = 0u;
                promoted             = true;

                // Keep vanilla completely ducked when custom audio was already playing (ZERO 3ms
                // vanilla burst on handoff!) and apply a clean 3 ms custom anti-click ramp.
                if (had_audio_) {
                    vanilla_duck_.reset(0.0f);
                    fade_custom_.reset(0.0f);
                    fade_custom_.ramp_to(1.0f, 144u);
                } else {
                    vanilla_duck_.reset(1.0f);
                    vanilla_duck_.ramp_to(0.0f, 144u);
                }

                // If mono->stereo upgrade happened inside the SAME mix_frame that the mono primary
                // already emitted, silence this single overlap tick on the new stereo wp so both
                // voices never double-emit frame M (+6 dB); stereo wp takes over cleanly at M+1!
                if (upgrade_mono_to_stereo && cache_valid_ && has_mix_frame &&
                    mix_frame == cache_mix_frame_) {
                    for (uint32_t i = 0u; i < kMixerFrameSize; ++i) {
                        ch0[i] = 0.0f;
                        if (ch1) ch1[i] = 0.0f;
                    }
                    return ActiveWaveOutcome::PrimaryPromoted;
                }
            } else {
                // Same primary_wp_: refresh liveness timestamp & channel count.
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
            if (cur_gen != last_gen_) {
                const bool same_sid = (sound_id == last_sid_);
                last_gen_   = cur_gen;
                had_audio_  = false;
                recovering_ = false;
                fade_custom_.reset(0.0f);
                fade_custom_.ramp_to(1.0f, fade_frames);
                if (!same_sid) {
                    vanilla_duck_.reset(1.0f);
                }
                vanilla_duck_.ramp_to(0.0f, fade_frames);
            } else if (sound_id != last_sid_) {
                if (had_audio_) {
                    vanilla_duck_.reset(0.0f); // ZERO vanilla burst during mid-song sound_id handoff
                } else {
                    constexpr uint32_t kHandoffFrames = 240u; // 5 ms at 48 kHz
                    vanilla_duck_.reset(1.0f);
                    vanilla_duck_.ramp_to(0.0f, kHandoffFrames);
                }
                fade_custom_.reset(0.0f);
                fade_custom_.ramp_to(1.0f, 144u); // 3 ms
            }
            last_sid_ = sound_id;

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
        if (last_sid_ != 0xFFFFu) {
            release_sid_ = last_sid_;
            release_env_.reset(vanilla_duck_.current());
            release_env_.ramp_to(1.0f, fade_frames);
            last_gen_           = 0u;
            last_sid_           = 0xFFFFu;
            primary_wp_          = 0u;
            primary_num_ch_      = 0u;
            primary_has_frame_   = false;
            fallback_miss_count_ = 0u;
            had_audio_          = false;
            recovering_         = false;
            cache_valid_        = false;
            rel_cache_valid_    = false;
            rel_has_seen_frame_ = has_mix_frame;
            rel_last_seen_frame_= mix_frame;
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
        return (last_sid_ != 0xFFFFu) ? last_sid_ : release_sid_;
    }
    bool      needs_inactive_work() const noexcept
    {
        return last_sid_ != 0xFFFFu || release_sid_ != 0xFFFFu;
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
