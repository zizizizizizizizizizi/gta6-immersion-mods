#pragma once
// MixFramePacer.hpp — Real-time-safe per-mix-tick audio pacer, headroom compensation,
// and neutral RadioTrackMixParams helper for CustomRadio.
//
// In GTA VI 1.0.2.1, multiple audWavePlayer instances (e.g. cabin speakers, exterior/open-door
// speakers, subwoofer, reverb sends) can share the SAME WP_SOUND_ID ([wp+0x34]) within a single
// 5.3333 ms audio mix tick (256 frames @ 48 kHz). audMixerDevice::MixBuffers (0x006D8DA0) calls
// inc dword ptr [g_AudioMixer + 0x1548] strictly ONCE per mix tick (RVA 0x006D9128; global
// g_AudioMixer @ RVA 0x0A924088, read directly by audWavePlayer::GenerateFrame @ 0x00035870).
//
// MixFramePacer guarantees:
//   1. pop_for_mixer(256) and FadeEnvelope stepping run STRICTLY ONCE per unique mix_frame,
//      preventing 2x-3x playback speed-up and alternating-block static when 2+ wave players
//      share a sound_id.
//   2. Every secondary wave player sharing sound_id in the same mix_frame reuses the exact
//      cached 256-sample stereo PCM block & envelopes while applying its own WP_HEADROOM gain
//      and ch0/ch1 buffer pointers.
//   3. Soft limiting runs at user-gain scale BEFORE post-limiter WP_HEADROOM pre-compensation
//      so +6..+12 dB headroom pre-boost is never crushed before audEnvironmentSound applies its
//      downstream 10^(-headroom_dB / 20) attenuation.
//   4. Vanilla fade-back (release_env) after EOF / stop / toggle-off is likewise paced once per
//      unique mix_frame so all speakers ramp cleanly back to 1.0x vanilla at exact 1.0x speed.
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

// Verified 0x135-byte RadioTrackMixParams layout passed to audRadioTrack::ApplyTransitionMixParams
// (RVA 0x02458530, VT_RadioTrack 0x061DA040 slot +0xA8) and reset to identity by
// audRadioTransition::Update (RVA 0x00E0F84E..0x00E0F89B + constants at RVA 0x0615BE80).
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
    // Returns true if custom audio was mixed (cache_got_ > 0), false if only vanilla ducking ran.
    // Sets out_is_primary_tick = true when this call consumed a fresh 256-sample block for a new
    // mix_frame, and false when reusing the cached block for a secondary speaker in the same tick.
    template <typename PopFn>
    bool process_active_wave(uint32_t mix_frame,
                             bool has_mix_frame,
                             uint64_t cur_gen,
                             uint16_t sound_id,
                             uint32_t fade_frames,
                             float user_gain_lin,
                             float headroom_comp_lin,
                             float* ch0,
                             float* ch1,
                             PopFn&& pop_fn,
                             bool& out_is_primary_tick) noexcept
    {
        out_is_primary_tick = false;
        release_sid_        = 0xFFFFu;
        rel_cache_valid_    = false;
        rel_has_seen_frame_ = false;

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
                // Seamless handoff across an underlying vanilla track boundary on the same station:
                // short anti-click crossfade onto the new vanilla wave player.
                constexpr uint32_t kHandoffFrames = 240u; // 5 ms at 48 kHz
                vanilla_duck_.reset(1.0f);
                vanilla_duck_.ramp_to(0.0f, kHandoffFrames);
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
                        // Smooth short fade-out across final partial block at EOF
                        tail = 1.0f - (static_cast<float>(i) / static_cast<float>(got));
                    }
                    cache_env_custom_[i]  = fade_custom_.next_sample() * tail;
                    cache_env_vanilla_[i] = vanilla_duck_.next_sample();
                }
                out_is_primary_tick = true;
            }
        }

        // Mix cached 256-sample block into THIS wave player's ch0/ch1 using THIS wave player's gain.
        if (cache_got_ == 0u) {
            for (uint32_t i = 0u; i < kMixerFrameSize; ++i) {
                const float g = cache_env_vanilla_[i];
                ch0[i] *= g;
                if (ch1) ch1[i] *= g;
            }
            return false;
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
        return true;
    }

    // Inactive pass-through path with smooth per-mix-frame vanilla fade-back on the previously
    // ducked sound_id so EOF/toggle/error stops never hard-pop back to 100% volume.
    // Returns true if release ducking was applied to this wave player.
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

    uint16_t pending_release_sound_id() const noexcept
    {
        return (last_sid_ != 0xFFFFu) ? last_sid_ : release_sid_;
    }
    bool     needs_inactive_work() const noexcept
    {
        return last_sid_ != 0xFFFFu || release_sid_ != 0xFFFFu;
    }
    uint16_t release_sound_id() const noexcept { return release_sid_; }
    uint32_t cached_got() const noexcept { return cache_got_; }
    bool     cached_hit_eof() const noexcept { return cache_hit_eof_; }

private:
    FadeEnvelope fade_custom_{};
    FadeEnvelope vanilla_duck_{};
    FadeEnvelope release_env_{};

    uint64_t last_gen_            = 0u;
    uint16_t last_sid_            = 0xFFFFu;
    uint16_t release_sid_         = 0xFFFFu;
    bool     had_audio_           = false;
    bool     recovering_          = false;

    bool     cache_valid_         = false;
    uint32_t cache_mix_frame_     = 0u;
    uint64_t cache_gen_           = 0u;
    uint32_t cache_got_           = 0u;
    bool     cache_hit_eof_       = false;
    float    cache_l_[kMixerFrameSize]{};
    float    cache_r_[kMixerFrameSize]{};
    float    cache_env_custom_[kMixerFrameSize]{};
    float    cache_env_vanilla_[kMixerFrameSize]{};

    bool     rel_cache_valid_     = false;
    uint32_t rel_cache_mix_frame_ = 0u;
    uint32_t rel_last_seen_frame_ = 0u;
    bool     rel_has_seen_frame_  = false;
    float    rel_cache_env_[kMixerFrameSize]{};
};

} // namespace custom_radio
