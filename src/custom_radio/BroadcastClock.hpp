#pragma once
// BroadcastClock.hpp — Continuous vanilla-style per-station live broadcast schedule & seek math.
// Pure C++20 header (zero Windows/VISE runtime dependency; directly unit-testable).
//
// Models each radio station as an independent always-on broadcast clock:
//   - While a custom song is "on air" on station S (`now_ms - track_started_ms < duration_ms`),
//     switching away to another station (or stepping out of the car) and tuning back to S
//     resumes THAT EXACT SAME SONG right at `seek_ms = now_ms - track_started_ms`.
//   - If the listener stays away past the end of that song (`elapsed_ms >= duration_ms`), the
//     station's broadcast schedule advances deterministically across subsequent tracks (or
//     mixed vanilla slots) and lands right at the live broadcast timestamp of whatever is now
//     on air — even across multi-track or multi-hour rollovers.
//   - If a track's duration is 0 (unprobed or corrupt header), falls back gracefully to a safe
//     default window without division-by-zero or infinite loops, and seeks to 0 ms.

#include "StationCatalog.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace custom_radio {

inline constexpr uint64_t kFallbackTrackDurationMs  = 210000u; // 3:30 fallback when duration_ms == 0
inline constexpr uint64_t kDefaultVanillaSlotMs     = 210000u; // 3:30 virtual vanilla slot window
inline constexpr uint64_t kSeekEndGuardMs           = 1500u;   // Don't seek into final 1.5s tail; roll to next track

struct BroadcastState {
    bool     initialized      = false;
    bool     active_is_custom = false;
    size_t   active_track_idx = static_cast<size_t>(-1);
    uint64_t slot_started_ms  = 0u;
    uint64_t slot_duration_ms = 0u;
};

struct BroadcastDecision {
    bool     play_custom          = false;
    size_t   track_idx            = static_cast<size_t>(-1);
    uint64_t seek_ms              = 0u;
    bool     resumed_same_track   = false;
    uint32_t tracks_rolled_over   = 0u;
};

class StationBroadcastClock {
public:
    void reset() noexcept
    {
        state_ = BroadcastState{};
    }

    const BroadcastState& state() const noexcept { return state_; }

    // Updates duration_ms for the currently on-air track if background duration probing
    // finished after the track started playing.
    void update_active_duration(size_t track_idx, uint64_t duration_ms) noexcept
    {
        if (state_.initialized && state_.active_is_custom &&
            state_.active_track_idx == track_idx && duration_ms > 0u) {
            state_.slot_duration_ms = duration_ms;
        }
    }

    // Re-synchronizes slot_started_ms when actual playback landed at `actual_pos_ms`
    // (e.g. VBR/FLAC seek-to-0 fallback) so the broadcast clock never diverges from audio.
    void sync_active_position(uint64_t now_ms, size_t track_idx, uint64_t actual_pos_ms) noexcept
    {
        if (state_.initialized && state_.active_is_custom &&
            state_.active_track_idx == track_idx) {
            state_.slot_started_ms = (now_ms >= actual_pos_ms) ? (now_ms - actual_pos_ms) : now_ms;
        }
    }

    // Shifts slot_started_ms forward by `delta_ms` when resuming paused audio in-place
    // without skipping frames (e.g. unknown-duration track) to prevent permanent clock lag.
    void shift_slot_start_ms(uint64_t delta_ms) noexcept
    {
        if (state_.initialized && state_.active_is_custom && delta_ms > 0u) {
            state_.slot_started_ms += delta_ms;
        }
    }

    // Resolves what should be on air at `now_ms` when tuning into this station (or returning to it).
    // `roll_custom_fn` is called ONLY when advancing into a brand-new broadcast slot (never while
    // the current slot is still on air!) and returns true if the new slot is a custom track.
    template <typename RollCustomFn>
    BroadcastDecision resolve_at(uint64_t now_ms,
                                 const std::vector<TrackEntry>& tracks,
                                 PlaylistSelector& selector,
                                 bool shuffle,
                                 bool always_custom,
                                 RollCustomFn&& roll_custom_fn)
    {
        BroadcastDecision dec{};
        if (tracks.empty()) {
            reset();
            return dec;
        }

        // First-ever tune to this station (or after full reset): start a fresh broadcast slot at now_ms.
        if (!state_.initialized) {
            return start_new_slot(now_ms, tracks, selector, shuffle, always_custom,
                                  roll_custom_fn, /*carry_offset_ms=*/0u, /*rolled_count=*/0u);
        }

        // Guard against clock rewind (should never happen with monotonic clock).
        if (now_ms < state_.slot_started_ms) {
            state_.slot_started_ms = now_ms;
        }

        // If the active custom track was quarantined or removed, immediately roll to a new slot at now_ms.
        if (state_.active_is_custom &&
            (state_.active_track_idx >= tracks.size() || tracks[state_.active_track_idx].failed)) {
            return start_new_slot(now_ms, tracks, selector, shuffle, always_custom,
                                  roll_custom_fn, /*carry_offset_ms=*/0u, /*rolled_count=*/1u);
        }

        // Refresh duration if the track's duration was probed after the slot started.
        if (state_.active_is_custom && state_.active_track_idx < tracks.size()) {
            const uint64_t known = tracks[state_.active_track_idx].duration_ms;
            if (known > 0u) {
                state_.slot_duration_ms = known;
            }
        }

        const uint64_t effective_dur = (state_.slot_duration_ms > 0u)
            ? state_.slot_duration_ms
            : (state_.active_is_custom ? kFallbackTrackDurationMs : kDefaultVanillaSlotMs);
        const uint64_t elapsed_ms = now_ms - state_.slot_started_ms;

        // Case 1: Same broadcast slot is STILL on air -> resume seamlessly right at live offset!
        const uint64_t cutoff_ms = (effective_dur > kSeekEndGuardMs)
            ? (effective_dur - kSeekEndGuardMs)
            : effective_dur;
        if (elapsed_ms < cutoff_ms) {
            dec.play_custom        = state_.active_is_custom;
            dec.track_idx          = state_.active_track_idx;
            dec.resumed_same_track = true;
            // Only seek into a custom track when we know its real duration and it exceeds the end guard.
            if (state_.active_is_custom && state_.active_track_idx < tracks.size() &&
                tracks[state_.active_track_idx].duration_ms > kSeekEndGuardMs) {
                dec.seek_ms = elapsed_ms;
            } else {
                dec.seek_ms = 0u;
            }
            return dec;
        }

        // Case 2: Listener was tuned away past the end of the previous slot -> advance along the
        // live station schedule until we land on the exact slot currently on air!
        uint64_t remaining_ms = (elapsed_ms >= effective_dur) ? (elapsed_ms - effective_dur) : 0u;

        // Fast-forward huge multi-hour gaps modulo total healthy cycle duration so the loop stays O(N).
        uint64_t cycle_dur_ms = 0u;
        size_t healthy = 0u;
        for (const auto& t : tracks) {
            if (!t.failed) {
                ++healthy;
                cycle_dur_ms += (t.duration_ms > 0u) ? t.duration_ms : kFallbackTrackDurationMs;
            }
        }
        if (healthy == 0u) {
            reset();
            return dec;
        }
        if (cycle_dur_ms > 0u && (remaining_ms / 4u) >= cycle_dur_ms) {
            remaining_ms %= cycle_dur_ms;
        }

        uint32_t rolled = 1u;
        constexpr uint32_t kMaxRollSteps = 128u;
        for (uint32_t step = 0u; step < kMaxRollSteps; ++step) {
            const bool want_custom = always_custom || roll_custom_fn();
            if (want_custom) {
                const size_t idx = selector.next(tracks, shuffle);
                if (idx >= tracks.size()) {
                    reset();
                    return dec;
                }
                const uint64_t real_dur = tracks[idx].duration_ms;
                const uint64_t dur = (real_dur > 0u) ? real_dur : kFallbackTrackDurationMs;
                const uint64_t cut = (dur > kSeekEndGuardMs) ? (dur - kSeekEndGuardMs) : dur;
                if (remaining_ms < cut || step + 1u == kMaxRollSteps) {
                    const bool can_seek = (real_dur > kSeekEndGuardMs);
                    const uint64_t clamped_off = (remaining_ms < cut && can_seek) ? remaining_ms : 0u;
                    state_.initialized      = true;
                    state_.active_is_custom = true;
                    state_.active_track_idx = idx;
                    state_.slot_started_ms  = (now_ms >= clamped_off) ? (now_ms - clamped_off) : now_ms;
                    state_.slot_duration_ms = real_dur;

                    dec.play_custom        = true;
                    dec.track_idx          = idx;
                    dec.seek_ms            = clamped_off;
                    dec.resumed_same_track = false;
                    dec.tracks_rolled_over = rolled;
                    return dec;
                }
                remaining_ms = (remaining_ms >= dur) ? (remaining_ms - dur) : 0u;
                ++rolled;
            } else {
                const uint64_t dur = kDefaultVanillaSlotMs;
                if (remaining_ms < dur || step + 1u == kMaxRollSteps) {
                    const uint64_t clamped_off = (remaining_ms < dur) ? remaining_ms : 0u;
                    state_.initialized      = true;
                    state_.active_is_custom = false;
                    state_.active_track_idx = static_cast<size_t>(-1);
                    state_.slot_started_ms  = (now_ms >= clamped_off) ? (now_ms - clamped_off) : now_ms;
                    state_.slot_duration_ms = dur;

                    dec.play_custom        = false;
                    dec.track_idx          = static_cast<size_t>(-1);
                    dec.seek_ms            = 0u;
                    dec.resumed_same_track = false;
                    dec.tracks_rolled_over = rolled;
                    return dec;
                }
                remaining_ms = (remaining_ms >= dur) ? (remaining_ms - dur) : 0u;
                ++rolled;
            }
        }

        return start_new_slot(now_ms, tracks, selector, shuffle, always_custom,
                              roll_custom_fn, /*carry_offset_ms=*/0u, rolled);
    }

    // Called when a custom track finishes naturally at EOF while tuned in, or when a vanilla
    // track changes while tuned in: starts the next broadcast slot cleanly at `now_ms`, `seek_ms = 0`.
    template <typename RollCustomFn>
    BroadcastDecision advance_next_slot(uint64_t now_ms,
                                        const std::vector<TrackEntry>& tracks,
                                        PlaylistSelector& selector,
                                        bool shuffle,
                                        bool always_custom,
                                        RollCustomFn&& roll_custom_fn)
    {
        return start_new_slot(now_ms, tracks, selector, shuffle, always_custom,
                              roll_custom_fn, /*carry_offset_ms=*/0u, /*rolled_count=*/1u);
    }

    // Forces an immediate jump to the next healthy custom track (NextTrackKey or corrupt quarantine).
    BroadcastDecision force_next_custom(uint64_t now_ms,
                                        const std::vector<TrackEntry>& tracks,
                                        PlaylistSelector& selector,
                                        bool shuffle)
    {
        return start_new_slot(now_ms, tracks, selector, shuffle, /*always_custom=*/true,
                              []() { return true; }, /*carry_offset_ms=*/0u, /*rolled_count=*/1u);
    }

    // Records that a vanilla song is currently on air while listening in mixed mode so rapid
    // station flips away & back keep vanilla on air until the vanilla window finishes (or track changes).
    void mark_vanilla_on_air(uint64_t now_ms, uint64_t slot_duration_ms = kDefaultVanillaSlotMs) noexcept
    {
        state_.initialized      = true;
        state_.active_is_custom = false;
        state_.active_track_idx = static_cast<size_t>(-1);
        state_.slot_started_ms  = now_ms;
        state_.slot_duration_ms = (slot_duration_ms > 0u) ? slot_duration_ms : kDefaultVanillaSlotMs;
    }

private:
    template <typename RollCustomFn>
    BroadcastDecision start_new_slot(uint64_t now_ms,
                                     const std::vector<TrackEntry>& tracks,
                                     PlaylistSelector& selector,
                                     bool shuffle,
                                     bool always_custom,
                                     RollCustomFn&& roll_custom_fn,
                                     uint64_t carry_offset_ms,
                                     uint32_t rolled_count)
    {
        BroadcastDecision dec{};
        const bool want_custom = always_custom || roll_custom_fn();
        if (want_custom) {
            const size_t idx = selector.next(tracks, shuffle);
            if (idx >= tracks.size()) {
                reset();
                return dec;
            }
            const uint64_t real_dur = tracks[idx].duration_ms;
            const uint64_t off = (real_dur > kSeekEndGuardMs && carry_offset_ms < real_dur - kSeekEndGuardMs)
                ? carry_offset_ms
                : 0u;
            state_.initialized      = true;
            state_.active_is_custom = true;
            state_.active_track_idx = idx;
            state_.slot_started_ms  = (now_ms >= off) ? (now_ms - off) : now_ms;
            state_.slot_duration_ms = real_dur;

            dec.play_custom        = true;
            dec.track_idx          = idx;
            dec.seek_ms            = off;
            dec.resumed_same_track = false;
            dec.tracks_rolled_over = rolled_count;
            return dec;
        }

        state_.initialized      = true;
        state_.active_is_custom = false;
        state_.active_track_idx = static_cast<size_t>(-1);
        state_.slot_started_ms  = now_ms;
        state_.slot_duration_ms = kDefaultVanillaSlotMs;

        dec.play_custom        = false;
        dec.track_idx          = static_cast<size_t>(-1);
        dec.seek_ms            = 0u;
        dec.resumed_same_track = false;
        dec.tracks_rolled_over = rolled_count;
        return dec;
    }

    BroadcastState state_{};
};

} // namespace custom_radio
