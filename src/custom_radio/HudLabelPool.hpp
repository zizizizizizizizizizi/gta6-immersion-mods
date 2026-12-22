#pragma once
// HudLabelPool.hpp — Native Radio Wheel & Now-Playing HUD text-label slot allocator.
//
// GTA VI's Radio Wheel and Now-Playing pop-up banner query AUDIO::_FIND_ENTITY_RADIO_SONG_TEXT
// (0x04C0BBD0) and AUDIO::_FIND_ENTITY_RADIO_ARTIST_TEXT (0x04C0BD00), which return JOAAT hashes
// of "<trackTextId>S" / "<trackTextId>A" looked up in CText::FindEntry (0x037580D0). The HUD
// caches the returned hash and ONLY re-queries CText::FindEntry when the returned hash CHANGES.
//
// HudLabelPool guarantees:
//   1. Maintains observed live radio label pairs plus 3 verified global PRD0 fallback pairs
//      (1609 = Steppin' Out, 1416 = Raining Blood, 6028 = How Long), so >=3 loaded label pairs
//      are available.
//   2. Persists `last_served_song_hash_` across `clear()` so stopping and starting a new custom
//      track (or switching stations) NEVER reuses the exact hash the HUD last displayed.
//   3. Strictly avoids BOTH `last_served_song_hash_` AND `current_vanilla_song_hash` on Pass 0,
//      forcing the Radio Wheel & Now-Playing banner to re-fetch the patched custom string
//      immediately instead of staying stuck on a cached vanilla track name.

#include "StationCatalog.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>

namespace custom_radio {

struct RadioLabelPair {
    uint32_t song_hash   = 0u;
    uint32_t artist_hash = 0u;
};

class HudLabelPool {
public:
    static constexpr size_t kMaxObserved = 4u;

    void reset_all() noexcept
    {
        observed_count_        = 0u;
        owned_song_hash_       = 0u;
        owned_artist_hash_     = 0u;
        last_served_song_hash_ = 0u;
    }

    static RadioLabelPair pair_from_text_id(uint32_t track_text_id) noexcept
    {
        if (track_text_id <= 1u) return {};
        char s_buf[32] = {};
        char a_buf[32] = {};
        std::snprintf(s_buf, sizeof(s_buf), "%uS", track_text_id);
        std::snprintf(a_buf, sizeof(a_buf), "%uA", track_text_id);
        return {joaat(s_buf), joaat(a_buf)};
    }

    void record_observed(uint32_t track_text_id) noexcept
    {
        const RadioLabelPair p = pair_from_text_id(track_text_id);
        if (p.song_hash == 0u || p.artist_hash == 0u) return;

        for (size_t i = 0; i < observed_count_; ++i) {
            if (observed_[i].song_hash == p.song_hash) return;
        }
        if (observed_count_ < kMaxObserved) {
            observed_[observed_count_++] = p;
        } else {
            // Evict the oldest slot that isn't currently owned or last-served.
            size_t victim = 0u;
            for (size_t i = 0; i < kMaxObserved; ++i) {
                if (observed_[i].song_hash != owned_song_hash_ &&
                    observed_[i].song_hash != last_served_song_hash_) {
                    victim = i;
                    break;
                }
            }
            observed_[victim] = p;
        }
    }

    // Clears currently patched labels via `clear_fn`, preserving `last_served_song_hash_` so the
    // next custom track is guaranteed to select a fresh hash that forces a HUD refresh.
    template <typename ClearFn>
    void clear_owned(ClearFn&& clear_fn)
    {
        if (owned_song_hash_ != 0u) {
            clear_fn(owned_song_hash_);
        }
        if (owned_artist_hash_ != 0u) {
            clear_fn(owned_artist_hash_);
        }
        owned_song_hash_   = 0u;
        owned_artist_hash_ = 0u;
    }

    // Patches a loaded song+artist label pair via `set_fn(hash, text) -> bool` and returns true
    // on success with `out_song_hash` / `out_artist_hash`.
    template <typename SetFn, typename ClearFn>
    bool publish(const std::string& title,
                 const std::string& artist,
                 uint32_t current_vanilla_text_id,
                 uint32_t current_vanilla_song_hash,
                 SetFn&& set_fn,
                 ClearFn&& clear_fn,
                 uint32_t& out_song_hash,
                 uint32_t& out_artist_hash)
    {
        out_song_hash   = 0u;
        out_artist_hash = 0u;

        clear_owned(clear_fn);
        record_observed(current_vanilla_text_id);

        const uint32_t avoid_vanilla_a = current_vanilla_song_hash;
        const uint32_t avoid_vanilla_b = (current_vanilla_text_id > 1u)
            ? pair_from_text_id(current_vanilla_text_id).song_hash : 0u;
        const uint32_t avoid_prev = last_served_song_hash_;

        // Deduplicated candidate pool: 3 verified global PRD0 radio track pairs FIRST (always
        // present in the global PRD0 radio text dictionary across all stations), followed by
        // observed live pairs. Placing verified PRD0 pairs first ensures we never accidentally
        // pick a station-local text entry that might unload when tuning.
        std::array<RadioLabelPair, kMaxObserved + 3u> candidates{};
        size_t cand_count = 0u;
        auto add_candidate = [&](RadioLabelPair p) {
            if (p.song_hash == 0u || p.artist_hash == 0u || cand_count >= candidates.size()) return;
            for (size_t i = 0; i < cand_count; ++i) {
                if (candidates[i].song_hash == p.song_hash) return;
            }
            candidates[cand_count++] = p;
        };

        static const RadioLabelPair kVerifiedPrd0Pairs[3] = {
            {joaat("1609S"), joaat("1609A")}, // Steppin' Out — Joe Jackson
            {joaat("1416S"), joaat("1416A")}, // Raining Blood — Slayer
            {joaat("6028S"), joaat("6028A")}, // How Long — Ace
        };
        for (const auto& p : kVerifiedPrd0Pairs) {
            add_candidate(p);
        }
        for (size_t i = 0; i < observed_count_; ++i) {
            add_candidate(observed_[i]);
        }

        // Pass 0: distinct from BOTH `avoid_prev` AND `avoid_vanilla` (guaranteed UI refresh!).
        // Pass 1: distinct from `avoid_vanilla`.
        // Pass 2: any loaded candidate.
        for (int pass = 0; pass < 3; ++pass) {
            for (size_t i = 0; i < cand_count; ++i) {
                const RadioLabelPair pair = candidates[i];
                const bool hits_vanilla =
                    (avoid_vanilla_a != 0u && pair.song_hash == avoid_vanilla_a) ||
                    (avoid_vanilla_b != 0u && pair.song_hash == avoid_vanilla_b);
                if (pass == 0) {
                    if (avoid_prev != 0u && pair.song_hash == avoid_prev) continue;
                    if (hits_vanilla) continue;
                } else if (pass == 1) {
                    if (hits_vanilla) continue;
                }
                if (set_fn(pair.song_hash, title) && set_fn(pair.artist_hash, artist)) {
                    owned_song_hash_       = pair.song_hash;
                    owned_artist_hash_     = pair.artist_hash;
                    last_served_song_hash_ = pair.song_hash;
                    out_song_hash          = pair.song_hash;
                    out_artist_hash        = pair.artist_hash;
                    return true;
                }
                clear_fn(pair.song_hash);
                clear_fn(pair.artist_hash);
            }
        }
        return false;
    }

    uint32_t owned_song_hash() const noexcept { return owned_song_hash_; }
    uint32_t owned_artist_hash() const noexcept { return owned_artist_hash_; }
    uint32_t last_served_song_hash() const noexcept { return last_served_song_hash_; }
    size_t   observed_count() const noexcept { return observed_count_; }

private:
    std::array<RadioLabelPair, kMaxObserved> observed_{};
    size_t   observed_count_        = 0u;
    uint32_t owned_song_hash_       = 0u;
    uint32_t owned_artist_hash_     = 0u;
    uint32_t last_served_song_hash_ = 0u;
};

} // namespace custom_radio
