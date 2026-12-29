#pragma once

// AutoJacketClock.hpp — Pure C++20 pause-aware active-gameplay clock for AutoJacket v1.4.0.
// Advances ONLY when unpaused (MISC::_GET_PAUSE_STATE_FLAGS == 0 && pause_menu not active)
// with per-tick dt clamped <= 250 ms so pausing right after armor breaks never expires
// WaitingSettle (MaxDeferMs) or LoadingCollection (3500 ms) timers.

#include <cstdint>

namespace auto_jacket {

struct ActiveGameplayClock {
    static constexpr uint64_t kInitialPlayMs = 1000u;
    static constexpr uint64_t kMaxStepMs     = 250u;

    uint64_t play_ms      = kInitialPlayMs;
    uint64_t last_wall_ms = 0u;

    [[nodiscard]] uint64_t now_ms() const noexcept { return play_ms; }

    uint64_t tick(uint64_t wall_ms, bool paused) noexcept
    {
        if (last_wall_ms == 0u) {
            last_wall_ms = wall_ms;
            return play_ms;
        }
        const uint64_t dt = (wall_ms > last_wall_ms) ? (wall_ms - last_wall_ms) : 0u;
        last_wall_ms = wall_ms;
        if (!paused && dt > 0u) {
            play_ms += (dt > kMaxStepMs) ? kMaxStepMs : dt;
        }
        return play_ms;
    }

    void reset_wall_anchor(uint64_t wall_ms = 0u) noexcept
    {
        last_wall_ms = wall_ms;
    }
};

} // namespace auto_jacket
