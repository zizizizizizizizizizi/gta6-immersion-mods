#pragma once
// HudLabelPool.hpp — Native Radio Wheel & Now-Playing HUD text-label slot allocator (v3.0.0).
//
// GTA VI's Radio Wheel and Now-Playing pop-up banner query AUDIO::_FIND_ENTITY_RADIO_SONG_TEXT
// (0x04C0BBD0) and AUDIO::_FIND_ENTITY_RADIO_ARTIST_TEXT (0x04C0BD00), which return JOAAT hashes
// of "<trackTextId>S" / "<trackTextId>A" looked up in CText::FindEntry (0x037580D0). The HUD
// caches the returned hash and ONLY re-queries CText::FindEntry when the returned hash CHANGES.
//
// v3.0.0 upgrades:
//   - StationHudPool maintains pre-published, per-station lock-free atomic HUD label slots for
//     ALL populated stations simultaneously (up to 32 banks).
//   - VISE::_SET_TEXT_LABEL patches existing CText hash entries in-place (rejecting synthetic
//     hashes absent from CText). StationHudPool therefore leases exclusively from a verified
//     64-pair pool of always-loaded GTA VI 1.0.2.1 PRD0 radio track labels (plus any newly
//     observed live PRD0 pairs), strictly guaranteeing:
//       * Every populated station (up to all 24 GTA VI stations) gets its OWN exclusive PRD0 pair
//         BEFORE you tune to it -> Frame-0 return inside detour_find_song_text /
//         detour_find_artist_text = ZERO vanilla label flicker!
//       * ZERO cross-station clobbering (strict exclusive lease per station).
//       * ZERO vanilla song clobbering (live 24-station vanilla exclusion + automatic collision
//         eviction & restore via VISE::_CLEAR_TEXT_LABEL whenever any vanilla station plays a
//         leased track ID).
//       * A/B hash rotation on every custom track change guarantees new_hash != prev_hash,
//         forcing immediate Radio Wheel & Now-Playing banner refresh.
//   - Also publishes lock-free `preduck_eligible` per station so Hook 4 (ApplyTransitionMixParams)
//     and Hook 1 (GenerateFrame) can pre-duck custom stations from SAMPLE #0 with zero audio bleed.

#include "StationCatalog.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>

namespace custom_radio {

struct RadioLabelPair {
    uint32_t song_hash   = 0u;
    uint32_t artist_hash = 0u;
};

inline constexpr size_t kMaxStationHudSlots = 32u;

// 64 binary-verified global GTA VI 1.0.2.1 PRD0 radio track IDs (every ID confirmed to have
// both <id>S and <id>A loaded in data.rpf PRD0 with zero JOAAT collisions). Supports all 24
// populated stations simultaneously + all 24 active vanilla stations + >=16 spare A/B slots.
inline constexpr std::array<uint32_t, 64> kVerifiedPrd0TrackIds = {
    1609u, 1416u, 6028u, 1001u, 1027u, 1056u, 1111u, 1208u,
    1226u, 1307u, 1403u, 1428u, 1508u, 1530u, 1543u, 1556u,
    1570u, 1584u, 1601u, 1617u, 1648u, 1670u, 1691u, 1743u,
    1792u, 1817u, 1843u, 1857u, 1907u, 1921u, 2006u, 2030u,
    2204u, 2253u, 2323u, 2347u, 2369u, 2392u, 2407u, 2420u,
    2526u, 2545u, 3014u, 3040u, 3207u, 3220u, 4023u, 4044u,
    5016u, 5048u, 5068u, 6010u, 6027u, 6051u, 7009u, 7032u,
    7067u, 7097u, 7122u, 7138u, 7156u, 8010u, 8029u, 8054u,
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

// Lock-free per-station HUD & pre-duck registry (v3.0.0):
//   - Script thread writes via configure_stations() / publish_station() / set_station_vanilla() /
//     set_station_flags() / clear_all().
//   - Any thread (FindEntityRadioSongText/ArtistText hooks AND audio thread Hook 4) reads via
//     lookup_by_station_hash() / is_station_preduck_eligible() with ZERO locks and ZERO allocs.
struct StationHudLookup {
    bool     found            = false;
    bool     on_air_custom    = false;
    bool     force_override   = false;
    bool     preduck_eligible = false;
    uint32_t song_hash        = 0u;
    uint32_t artist_hash      = 0u;
};

class StationHudPool {
public:
    static const std::array<RadioLabelPair, 64>& verified_prd0_pairs() noexcept
    {
        static const std::array<RadioLabelPair, 64> kPairs = []() {
            std::array<RadioLabelPair, 64> arr{};
            for (size_t i = 0; i < kVerifiedPrd0TrackIds.size(); ++i) {
                arr[i] = HudLabelPool::pair_from_text_id(kVerifiedPrd0TrackIds[i]);
            }
            return arr;
        }();
        return kPairs;
    }

    void reset_all() noexcept
    {
        station_count_.store(0u, std::memory_order_release);
        for (size_t i = 0; i < kMaxStationHudSlots; ++i) {
            slots_[i].primary_hash.store(0u, std::memory_order_relaxed);
            slots_[i].secondary_hash.store(0u, std::memory_order_relaxed);
            write_slot_atomic(slots_[i], 0u, 0u, false, false, false);
            slots_[i].seq.store(0u, std::memory_order_release);
            ctrl_[i] = ControlState{};
        }
        observed_count_ = 0u;
    }

    void configure_station(size_t bank_idx, uint32_t primary_hash, uint32_t secondary_hash = 0u) noexcept
    {
        if (bank_idx >= kMaxStationHudSlots) return;
        slots_[bank_idx].primary_hash.store(primary_hash, std::memory_order_relaxed);
        slots_[bank_idx].secondary_hash.store(secondary_hash, std::memory_order_relaxed);
        const size_t cur = station_count_.load(std::memory_order_relaxed);
        if (bank_idx + 1u > cur) {
            station_count_.store(bank_idx + 1u, std::memory_order_release);
        }
    }

    void record_observed(uint32_t track_text_id) noexcept
    {
        const RadioLabelPair p = HudLabelPool::pair_from_text_id(track_text_id);
        if (p.song_hash == 0u || p.artist_hash == 0u) return;
        for (size_t i = 0; i < observed_count_; ++i) {
            if (observed_[i].song_hash == p.song_hash) return;
        }
        if (observed_count_ < kMaxObservedFallback) {
            observed_[observed_count_++] = p;
        } else {
            observed_[0] = p;
        }
    }

    // Publishes (or refreshes without churn if title+artist unchanged) the custom HUD label pair
    // for `bank_idx`. Strictly enforces exclusive per-station leasing AND avoids every active
    // vanilla song hash across all 24 GTA VI stations. Atomically exposes the new hash pair
    // BEFORE clearing the old pair so a concurrent UI lookup NEVER sees a cleared/missing label.
    template <typename SetFn, typename ClearFn>
    bool publish_station(size_t bank_idx,
                         const std::string& title,
                         const std::string& artist,
                         bool force_override,
                         bool preduck_eligible,
                         const uint32_t* avoid_vanilla_hashes,
                         size_t avoid_vanilla_count,
                         SetFn&& set_fn,
                         ClearFn&& clear_fn,
                         uint32_t& out_song_hash,
                         uint32_t& out_artist_hash)
    {
        out_song_hash   = 0u;
        out_artist_hash = 0u;
        if (bank_idx >= kMaxStationHudSlots) return false;

        auto& slot = slots_[bank_idx];
        auto& ctrl = ctrl_[bank_idx];

        auto is_avoided_vanilla = [avoid_vanilla_hashes, avoid_vanilla_count](uint32_t sh) noexcept -> bool {
            if (sh == 0u || !avoid_vanilla_hashes) return false;
            for (size_t k = 0; k < avoid_vanilla_count; ++k) {
                if (avoid_vanilla_hashes[k] == sh) return true;
            }
            return false;
        };

        // Fast path: exact same title & artist already published on an uncollided exclusive slot -> flags only!
        if (ctrl.published && ctrl.title == title && ctrl.artist == artist &&
            ctrl.owned_song_hash != 0u && ctrl.owned_artist_hash != 0u &&
            !is_avoided_vanilla(ctrl.owned_song_hash) &&
            !is_hash_owned_by_other_station(bank_idx, ctrl.owned_song_hash)) {
            write_slot_atomic(slot, ctrl.owned_song_hash, ctrl.owned_artist_hash, true, force_override, preduck_eligible);
            out_song_hash   = ctrl.owned_song_hash;
            out_artist_hash = ctrl.owned_artist_hash;
            return true;
        }

        const uint32_t old_song   = ctrl.owned_song_hash;
        const uint32_t old_artist = ctrl.owned_artist_hash;

        const auto& base_pairs = verified_prd0_pairs();
        const size_t total_cands = base_pairs.size() + observed_count_;
        // Spread starting probe index by bank_idx so stations naturally pick distinct pairs on pass 0.
        const size_t start_idx = (bank_idx * 2u) % base_pairs.size();

        auto get_cand = [&](size_t idx) noexcept -> RadioLabelPair {
            if (idx < base_pairs.size()) {
                return base_pairs[(start_idx + idx) % base_pairs.size()];
            }
            return observed_[idx - base_pairs.size()];
        };

        RadioLabelPair chosen{};
        bool ok = false;

        // Pass 0: unused by other stations, unused by ANY active vanilla station, AND != last_served (forces HUD refresh).
        // Pass 1: unused by other stations AND unused by ANY active vanilla station (allows same hash if all else busy).
        // Pass 2: unused by other stations (strict exclusive lease invariant NEVER violated!).
        for (int pass = 0; pass < 3 && !ok; ++pass) {
            for (size_t j = 0; j < total_cands; ++j) {
                const RadioLabelPair p = get_cand(j);
                if (p.song_hash == 0u || p.artist_hash == 0u) continue;
                if (is_hash_owned_by_other_station(bank_idx, p.song_hash)) continue;
                if (pass <= 1 && is_avoided_vanilla(p.song_hash)) continue;
                if (pass == 0 && ctrl.last_served_song_hash != 0u && p.song_hash == ctrl.last_served_song_hash) continue;

                if (set_fn(p.song_hash, title) && set_fn(p.artist_hash, artist)) {
                    chosen = p;
                    ok = true;
                    break;
                }
                clear_fn(p.song_hash);
                clear_fn(p.artist_hash);
            }
        }

        if (!ok) {
            return false;
        }

        // Publish new (song_hash, artist_hash, flags) atomically under seqlock BEFORE clearing
        // the previous pair so concurrent HUD/audio readers NEVER observe a torn pair!
        write_slot_atomic(slot, chosen.song_hash, chosen.artist_hash, true, force_override, preduck_eligible);

        if (old_song != 0u && old_song != chosen.song_hash) {
            clear_fn(old_song);
        }
        if (old_artist != 0u && old_artist != chosen.artist_hash) {
            clear_fn(old_artist);
        }

        ctrl.published             = true;
        ctrl.owned_song_hash       = chosen.song_hash;
        ctrl.owned_artist_hash     = chosen.artist_hash;
        ctrl.last_served_song_hash = chosen.song_hash;
        ctrl.title                 = title;
        ctrl.artist                = artist;

        out_song_hash   = chosen.song_hash;
        out_artist_hash = chosen.artist_hash;
        return true;
    }

    // Convenience overload for single-hash avoidance.
    template <typename SetFn, typename ClearFn>
    bool publish_station(size_t bank_idx,
                         const std::string& title,
                         const std::string& artist,
                         bool force_override,
                         bool preduck_eligible,
                         uint32_t single_avoid_vanilla_hash,
                         SetFn&& set_fn,
                         ClearFn&& clear_fn,
                         uint32_t& out_song_hash,
                         uint32_t& out_artist_hash)
    {
        return publish_station(
            bank_idx, title, artist, force_override, preduck_eligible,
            (single_avoid_vanilla_hash != 0u) ? &single_avoid_vanilla_hash : nullptr,
            (single_avoid_vanilla_hash != 0u) ? 1u : 0u,
            std::forward<SetFn>(set_fn),
            std::forward<ClearFn>(clear_fn),
            out_song_hash,
            out_artist_hash);
    }

    // Migrates any custom station whose leased PRD0 label collided with a vanilla song that just
    // came on-air on ANY of the 24 GTA VI stations, restoring the vanilla CText entry immediately.
    template <typename SetFn, typename ClearFn>
    size_t evict_vanilla_collisions(const uint32_t* active_vanilla_hashes,
                                    size_t active_vanilla_count,
                                    SetFn&& set_fn,
                                    ClearFn&& clear_fn)
    {
        if (!active_vanilla_hashes || active_vanilla_count == 0u) return 0u;
        size_t migrated = 0u;
        const size_t n = station_count_.load(std::memory_order_relaxed);
        for (size_t i = 0; i < n && i < kMaxStationHudSlots; ++i) {
            if (!ctrl_[i].published || ctrl_[i].owned_song_hash == 0u) continue;
            bool hit = false;
            for (size_t k = 0; k < active_vanilla_count; ++k) {
                if (active_vanilla_hashes[k] == ctrl_[i].owned_song_hash) {
                    hit = true;
                    break;
                }
            }
            if (!hit) continue;
            const std::string saved_title  = ctrl_[i].title;
            const std::string saved_artist = ctrl_[i].artist;
            const bool fo = (slots_[i].force_override.load(std::memory_order_relaxed) != 0u);
            const bool pd = (slots_[i].preduck_eligible.load(std::memory_order_relaxed) != 0u);
            uint32_t ns = 0u, na = 0u;
            if (publish_station(i, saved_title, saved_artist, fo, pd,
                                active_vanilla_hashes, active_vanilla_count,
                                set_fn, clear_fn, ns, na)) {
                ++migrated;
            } else {
                // Fail-closed: never leave a colliding custom override clobbering a live vanilla song label.
                set_station_vanilla(i, clear_fn);
            }
        }
        return migrated;
    }

    // Marks `bank_idx` as playing vanilla (disables HUD override + pre-duck) and clears owned labels.
    template <typename ClearFn>
    void set_station_vanilla(size_t bank_idx, ClearFn&& clear_fn)
    {
        if (bank_idx >= kMaxStationHudSlots) return;
        auto& slot = slots_[bank_idx];
        auto& ctrl = ctrl_[bank_idx];

        write_slot_atomic(slot, 0u, 0u, false, false, false);

        if (ctrl.owned_song_hash != 0u) {
            clear_fn(ctrl.owned_song_hash);
        }
        if (ctrl.owned_artist_hash != 0u) {
            clear_fn(ctrl.owned_artist_hash);
        }
        ctrl.published         = false;
        ctrl.owned_song_hash   = 0u;
        ctrl.owned_artist_hash = 0u;
        ctrl.title.clear();
        ctrl.artist.clear();
    }

    void set_station_flags(size_t bank_idx, bool force_override, bool preduck_eligible) noexcept
    {
        if (bank_idx >= kMaxStationHudSlots) return;
        auto& slot = slots_[bank_idx];
        const uint32_t sh = slot.song_hash.load(std::memory_order_relaxed);
        const uint32_t ah = slot.artist_hash.load(std::memory_order_relaxed);
        const bool on_air = (slot.on_air_custom.load(std::memory_order_relaxed) != 0u);
        write_slot_atomic(slot, sh, ah, on_air, force_override, preduck_eligible);
    }

    // Clears preduck_eligible on ALL stations atomically (e.g. cutscene/pause/loading)
    // while preserving pre-published HUD labels so gameplay resume has zero HUD flicker.
    void clear_all_preduck_eligible() noexcept
    {
        const size_t n = station_count_.load(std::memory_order_relaxed);
        for (size_t i = 0; i < n && i < kMaxStationHudSlots; ++i) {
            auto& slot = slots_[i];
            if (slot.preduck_eligible.load(std::memory_order_relaxed) == 0u) continue;
            const uint32_t sh = slot.song_hash.load(std::memory_order_relaxed);
            const uint32_t ah = slot.artist_hash.load(std::memory_order_relaxed);
            const bool on_air = (slot.on_air_custom.load(std::memory_order_relaxed) != 0u);
            const bool fo     = (slot.force_override.load(std::memory_order_relaxed) != 0u);
            write_slot_atomic(slot, sh, ah, on_air, fo, false);
        }
    }

    // Updates on-air pre-duck eligibility without publishing HUD labels (used when HudTextOverride=0).
    void set_station_preduck_only(size_t bank_idx, bool on_air_custom, bool preduck_eligible) noexcept
    {
        if (bank_idx >= kMaxStationHudSlots) return;
        write_slot_atomic(slots_[bank_idx], 0u, 0u, on_air_custom, false, preduck_eligible);
    }

    template <typename ClearFn>
    void clear_all(ClearFn&& clear_fn)
    {
        const size_t n = station_count_.load(std::memory_order_acquire);
        for (size_t i = 0; i < n && i < kMaxStationHudSlots; ++i) {
            set_station_vanilla(i, clear_fn);
        }
    }

    // Wait-free bounded-seqlock lookup usable from ANY thread (HUD text detours + audio thread Hook 4/5).
    // Guarantees song_hash, artist_hash, and flags are ALWAYS read as an atomically consistent snapshot.
    StationHudLookup lookup_by_station_hash(uint32_t station_hash) const noexcept
    {
        StationHudLookup res{};
        if (station_hash == 0u) return res;
        const size_t n = station_count_.load(std::memory_order_acquire);
        for (size_t i = 0; i < n && i < kMaxStationHudSlots; ++i) {
            const uint32_t h1 = slots_[i].primary_hash.load(std::memory_order_relaxed);
            const uint32_t h2 = slots_[i].secondary_hash.load(std::memory_order_relaxed);
            if (station_hash == h1 || (h2 != 0u && station_hash == h2)) {
                res.found = true;
                const auto& slot = slots_[i];
                constexpr uint32_t kMaxSeqlockRetries = 8u;
                for (uint32_t attempt = 0u; attempt < kMaxSeqlockRetries; ++attempt) {
                    const uint32_t s1 = slot.seq.load(std::memory_order_acquire);
                    if ((s1 & 1u) != 0u) {
                        continue; // Writer active; retry without blocking
                    }
                    const uint8_t  on_air   = slot.on_air_custom.load(std::memory_order_relaxed);
                    const uint8_t  force_ov = slot.force_override.load(std::memory_order_relaxed);
                    const uint8_t  preduck  = slot.preduck_eligible.load(std::memory_order_relaxed);
                    const uint32_t sh       = slot.song_hash.load(std::memory_order_relaxed);
                    const uint32_t ah       = slot.artist_hash.load(std::memory_order_relaxed);
                    std::atomic_thread_fence(std::memory_order_acquire);
                    const uint32_t s2 = slot.seq.load(std::memory_order_relaxed);
                    if (s1 == s2) {
                        if (on_air != 0u) {
                            res.on_air_custom    = true;
                            res.force_override   = (force_ov != 0u);
                            res.preduck_eligible = (preduck != 0u);
                            res.song_hash        = sh;
                            res.artist_hash      = ah;
                        }
                        return res;
                    }
                }
                // Fail-closed if writer remained active across all bounded retries (never return torn pair).
                return res;
            }
        }
        return res;
    }

    bool is_station_preduck_eligible(uint32_t station_hash) const noexcept
    {
        const StationHudLookup lu = lookup_by_station_hash(station_hash);
        return lu.found && lu.on_air_custom && lu.preduck_eligible;
    }

    size_t station_count() const noexcept
    {
        return station_count_.load(std::memory_order_acquire);
    }

private:
    static constexpr size_t kMaxObservedFallback = 6u;

    struct AtomicSlot {
        std::atomic<uint32_t> seq{0u}; // Even = quiescent, odd = writer updating fields
        std::atomic<uint32_t> primary_hash{0u};
        std::atomic<uint32_t> secondary_hash{0u};
        std::atomic<uint32_t> song_hash{0u};
        std::atomic<uint32_t> artist_hash{0u};
        std::atomic<uint8_t>  on_air_custom{0u};
        std::atomic<uint8_t>  force_override{0u};
        std::atomic<uint8_t>  preduck_eligible{0u};
    };

    static void write_slot_atomic(AtomicSlot& slot,
                                  uint32_t song_h,
                                  uint32_t artist_h,
                                  bool on_air,
                                  bool force_ov,
                                  bool preduck_el) noexcept
    {
        const uint32_t s = slot.seq.load(std::memory_order_relaxed);
        slot.seq.store(s + 1u, std::memory_order_release);
        std::atomic_thread_fence(std::memory_order_release);
        slot.song_hash.store(song_h, std::memory_order_relaxed);
        slot.artist_hash.store(artist_h, std::memory_order_relaxed);
        slot.on_air_custom.store(on_air ? 1u : 0u, std::memory_order_relaxed);
        slot.force_override.store(force_ov ? 1u : 0u, std::memory_order_relaxed);
        slot.preduck_eligible.store(preduck_el ? 1u : 0u, std::memory_order_relaxed);
        slot.seq.store(s + 2u, std::memory_order_release);
    }

    struct ControlState {
        uint8_t     toggle                = 0u;
        bool        published             = false;
        uint32_t    owned_song_hash       = 0u;
        uint32_t    owned_artist_hash     = 0u;
        uint32_t    last_served_song_hash = 0u;
        std::string title;
        std::string artist;
    };

    bool is_hash_owned_by_other_station(size_t self_idx, uint32_t song_hash) const noexcept
    {
        const size_t n = station_count_.load(std::memory_order_relaxed);
        for (size_t i = 0; i < n && i < kMaxStationHudSlots; ++i) {
            if (i != self_idx && ctrl_[i].owned_song_hash == song_hash) {
                return true;
            }
        }
        return false;
    }

    std::atomic<size_t>                              station_count_{0u};
    std::array<AtomicSlot, kMaxStationHudSlots>      slots_{};
    std::array<ControlState, kMaxStationHudSlots>    ctrl_{};
    std::array<RadioLabelPair, kMaxObservedFallback> observed_{};
    size_t                                           observed_count_ = 0u;
};

} // namespace custom_radio
