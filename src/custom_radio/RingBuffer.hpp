#pragma once
// RingBuffer.hpp — Lock-free, allocation-free SPSC stereo float32 ring buffer,
// sample-accurate fade-in/out envelope, headroom/gain math, and soft limiter.
// Strictly safe for real-time 48 kHz audio-thread consumption (zero locks, zero allocs, zero I/O).

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace custom_radio {

inline constexpr uint32_t kRadioSampleRate = 48000u;
inline constexpr uint32_t kMixerFrameSize  = 256u;

inline float db_to_linear(float db)
{
    if (!std::isfinite(db)) return 1.0f;
    const float clamped = std::clamp(db, -60.0f, 24.0f);
    return std::pow(10.0f, clamped * 0.05f);
}

// Transparent soft limiter: linear up to |x| <= 0.90, smooth asymptotic knee approaching 0.99
// so hot masters or summed gain offsets never hard-clip or pop in the mixer.
inline float soft_limit(float x)
{
    if (!std::isfinite(x)) return 0.0f;
    constexpr float kKnee = 0.90f;
    constexpr float kHead = 0.09f; // asymptote at 0.99
    const float ax = std::fabs(x);
    if (ax <= kKnee) return x;
    const float excess = (ax - kKnee) / kHead;
    const float limited = kKnee + kHead * (excess / (1.0f + excess));
    return (x >= 0.0f) ? limited : -limited;
}

// Single-Producer Single-Consumer lock-free stereo ring buffer.
// CapacityFrames MUST be a power of 2 (default 65536 = ~1.365 s at 48 kHz).
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324) // structure padded due to alignas(64) cache-line separation
#endif
template <uint32_t CapacityFrames = 65536u>
class SpscStereoRingBuffer {
    static_assert((CapacityFrames & (CapacityFrames - 1u)) == 0u, "CapacityFrames must be power of two");
    static_assert(CapacityFrames >= 1024u, "CapacityFrames must be >= 1024");

public:
    static constexpr uint32_t kMask = CapacityFrames - 1u;

    void reset_when_quiescent()
    {
        write_pos_.store(0u, std::memory_order_relaxed);
        read_pos_.store(0u, std::memory_order_relaxed);
        eof_.store(false, std::memory_order_relaxed);
        generation_.store(0u, std::memory_order_release);
    }

    void begin_generation(uint64_t gen)
    {
        write_pos_.store(0u, std::memory_order_relaxed);
        read_pos_.store(0u, std::memory_order_relaxed);
        eof_.store(false, std::memory_order_relaxed);
        generation_.store(gen, std::memory_order_release);
    }

    uint64_t generation() const noexcept
    {
        return generation_.load(std::memory_order_acquire);
    }

    void mark_eof() noexcept
    {
        eof_.store(true, std::memory_order_release);
    }

    bool is_eof() const noexcept
    {
        return eof_.load(std::memory_order_acquire);
    }

    uint32_t available_read() const noexcept
    {
        const uint32_t w = write_pos_.load(std::memory_order_acquire);
        const uint32_t r = read_pos_.load(std::memory_order_relaxed);
        return w - r;
    }

    uint32_t available_write() const noexcept
    {
        const uint32_t w = write_pos_.load(std::memory_order_relaxed);
        const uint32_t r = read_pos_.load(std::memory_order_acquire);
        return CapacityFrames - (w - r);
    }

    // Producer-only: pushes up to `frames` interleaved [L, R, L, R...] float32 stereo frames.
    // Returns number of frames actually written.
    uint32_t push_interleaved(const float* interleaved_lr, uint32_t frames) noexcept
    {
        if (!interleaved_lr || frames == 0u) return 0u;
        const uint32_t avail = available_write();
        const uint32_t n = (frames < avail) ? frames : avail;
        if (n == 0u) return 0u;

        uint32_t w = write_pos_.load(std::memory_order_relaxed);
        for (uint32_t i = 0u; i < n; ++i) {
            const uint32_t slot = (w + i) & kMask;
            const float l = interleaved_lr[i * 2u];
            const float r = interleaved_lr[i * 2u + 1u];
            left_[slot]  = std::isfinite(l) ? l : 0.0f;
            right_[slot] = std::isfinite(r) ? r : 0.0f;
        }
        write_pos_.store(w + n, std::memory_order_release);
        return n;
    }

    // Consumer-only (real-time audio thread): pops up to `frames` planar float32 samples.
    // Strictly wait-free, zero locks, zero allocations.
    uint32_t pop_planar(float* out_l, float* out_r, uint32_t frames) noexcept
    {
        if (!out_l || !out_r || frames == 0u) return 0u;
        const uint32_t avail = available_read();
        const uint32_t n = (frames < avail) ? frames : avail;
        if (n == 0u) return 0u;

        const uint32_t r = read_pos_.load(std::memory_order_relaxed);
        const uint32_t start = r & kMask;
        const uint32_t first = (std::min)(n, CapacityFrames - start);
        std::memcpy(out_l, left_.data() + start, first * sizeof(float));
        std::memcpy(out_r, right_.data() + start, first * sizeof(float));
        if (first < n) {
            const uint32_t rem = n - first;
            std::memcpy(out_l + first, left_.data(), rem * sizeof(float));
            std::memcpy(out_r + first, right_.data(), rem * sizeof(float));
        }
        read_pos_.store(r + n, std::memory_order_release);
        return n;
    }

    // Consumer-only (real-time audio thread): discards up to `frames` buffered frames in O(1).
    uint32_t discard_frames(uint32_t frames) noexcept
    {
        if (frames == 0u) return 0u;
        const uint32_t avail = available_read();
        const uint32_t n = (frames < avail) ? frames : avail;
        if (n == 0u) return 0u;
        const uint32_t r = read_pos_.load(std::memory_order_relaxed);
        read_pos_.store(r + n, std::memory_order_release);
        return n;
    }

private:
    alignas(64) std::atomic<uint32_t> write_pos_{0u};
    alignas(64) std::atomic<uint32_t> read_pos_{0u};
    alignas(64) std::atomic<bool>     eof_{false};
    alignas(64) std::atomic<uint64_t> generation_{0u};

    std::array<float, CapacityFrames> left_{};
    std::array<float, CapacityFrames> right_{};
};
#ifdef _MSC_VER
#pragma warning(pop)
#endif

// Sample-accurate smooth fade envelope (raised-cosine S-curve) to prevent clicks/pops on
// track start, track stop, station switch, and EOF transitions.
class FadeEnvelope {
public:
    static constexpr uint32_t kDefaultFadeFrames = 1200u; // 25 ms at 48 kHz

    void reset(float initial_gain = 0.0f) noexcept
    {
        current_ = std::clamp(initial_gain, 0.0f, 1.0f);
        start_   = current_;
        target_  = current_;
        pos_     = 0u;
        len_     = 0u;
    }

    void ramp_to(float target_gain, uint32_t duration_frames = kDefaultFadeFrames) noexcept
    {
        const float clamped = std::clamp(target_gain, 0.0f, 1.0f);
        if (duration_frames == 0u) {
            current_ = clamped;
            start_   = clamped;
            target_  = clamped;
            pos_     = 0u;
            len_     = 0u;
            return;
        }
        if (std::fabs(clamped - target_) < 1e-5f && len_ > 0u) {
            return; // Already ramping to this target
        }
        start_  = current_;
        target_ = clamped;
        pos_    = 0u;
        len_    = duration_frames;
    }

    float next_sample() noexcept
    {
        if (len_ == 0u || pos_ >= len_) {
            current_ = target_;
            len_ = 0u;
            return current_;
        }
        ++pos_;
        const float t = static_cast<float>(pos_) / static_cast<float>(len_);
        // Raised-cosine S-curve: 0.5 - 0.5 * cos(pi * t)
        constexpr float kPi = 3.14159265358979323846f;
        const float s = 0.5f - 0.5f * std::cos(kPi * t);
        current_ = start_ + (target_ - start_) * s;
        if (pos_ >= len_) {
            current_ = target_;
            len_ = 0u;
        }
        return current_;
    }

    float current() const noexcept { return current_; }
    float target() const noexcept  { return target_; }
    bool  is_ramping() const noexcept { return len_ > 0u && pos_ < len_; }

private:
    float    current_ = 0.0f;
    float    start_   = 0.0f;
    float    target_  = 0.0f;
    uint32_t pos_     = 0u;
    uint32_t len_     = 0u;
};

} // namespace custom_radio
