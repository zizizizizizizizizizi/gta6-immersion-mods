#pragma once

// BystanderPolicy.hpp — Pure C++20 lock-free state & decision policy for InnocentBystander v1.4.0.
// Zero Windows/VISE runtime dependencies so it compiles both inside InnocentBystander.asi and in
// standalone C++20 unit tests verifying all Good Samaritan, self-defense, and vanilla boundaries.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace innocent_bystander {

constexpr size_t kAttackerRingSize = 8u;
constexpr size_t kThreatRingSize   = 16u;

struct EntityTimeSlot {
    std::atomic<uint64_t> entity_ptr{0u};
    std::atomic<uint64_t> last_seen_ms{0u};
};

template <size_t N>
class AtomicEntityWindow {
public:
    void clear() noexcept
    {
        next_slot_.store(0u, std::memory_order_relaxed);
        for (auto& slot : slots_) {
            slot.last_seen_ms.store(0u, std::memory_order_release);
            slot.entity_ptr.store(0u, std::memory_order_relaxed);
        }
    }

    void record(uint64_t entity_key, uint64_t now_ms) noexcept
    {
        if (entity_key == 0u || now_ms == 0u)
            return;

        // Refresh existing entry if already tracked.
        for (auto& slot : slots_) {
            if (slot.entity_ptr.load(std::memory_order_relaxed) == entity_key) {
                slot.last_seen_ms.store(now_ms, std::memory_order_release);
                return;
            }
        }

        const uint32_t idx = next_slot_.fetch_add(1u, std::memory_order_relaxed) % static_cast<uint32_t>(N);
        auto& slot = slots_[idx];
        slot.last_seen_ms.store(0u, std::memory_order_release);
        slot.entity_ptr.store(entity_key, std::memory_order_relaxed);
        slot.last_seen_ms.store(now_ms, std::memory_order_release);
    }

    bool contains(uint64_t entity_key, uint64_t now_ms, uint64_t window_ms) const noexcept
    {
        if (entity_key == 0u || window_ms == 0u)
            return false;

        for (const auto& slot : slots_) {
            const uint64_t t1 = slot.last_seen_ms.load(std::memory_order_acquire);
            if (t1 == 0u || now_ms < t1 || (now_ms - t1) > window_ms)
                continue;
            const uint64_t ptr = slot.entity_ptr.load(std::memory_order_relaxed);
            const uint64_t t2 = slot.last_seen_ms.load(std::memory_order_acquire);
            if (t1 == t2 && ptr == entity_key)
                return true;
        }
        return false;
    }

    bool has_any(uint64_t now_ms, uint64_t window_ms) const noexcept
    {
        if (window_ms == 0u)
            return false;

        for (const auto& slot : slots_) {
            const uint64_t t1 = slot.last_seen_ms.load(std::memory_order_acquire);
            if (t1 == 0u || now_ms < t1 || (now_ms - t1) > window_ms)
                continue;
            const uint64_t ptr = slot.entity_ptr.load(std::memory_order_relaxed);
            const uint64_t t2 = slot.last_seen_ms.load(std::memory_order_acquire);
            if (t1 == t2 && ptr != 0u)
                return true;
        }
        return false;
    }

    uint32_t count_active(uint64_t now_ms, uint64_t window_ms) const noexcept
    {
        if (window_ms == 0u)
            return 0u;
        uint32_t count = 0u;
        for (const auto& slot : slots_) {
            const uint64_t t1 = slot.last_seen_ms.load(std::memory_order_acquire);
            if (t1 == 0u || now_ms < t1 || (now_ms - t1) > window_ms)
                continue;
            const uint64_t ptr = slot.entity_ptr.load(std::memory_order_relaxed);
            const uint64_t t2 = slot.last_seen_ms.load(std::memory_order_acquire);
            if (t1 == t2 && ptr != 0u)
                ++count;
        }
        return count;
    }

private:
    std::atomic<uint32_t> next_slot_{0u};
    std::array<EntityTimeSlot, N> slots_{};
};

struct PolicyConfigSnapshot {
    bool     enabled                 = true;
    bool     protect_only_when_clean = true;
    bool     disable_in_missions     = true;
    uint64_t offense_grace_ms        = 8000u;
    bool     allow_self_defense      = true;
    uint64_t self_defense_window_ms  = 15000u;
    bool     allow_good_samaritan    = true;
    uint64_t good_samaritan_window_ms = 12000u;
};

struct PolicyState {
    std::atomic<bool>     initialized{false};
    std::atomic<bool>     in_mission{false};
    std::atomic<bool>     in_cutscene{false};
    std::atomic<int32_t>  wanted_level{0};
    std::atomic<uint64_t> last_offense_ms{0u};
    // Hard-offense taint (aiming at cop, damaging cop/innocent civilian, carjacking, trespassing,
    // reckless high-speed collision): immediately revokes Good Samaritan & bystander protection
    // for the offense grace window so cop/civilian hits and unrelated crimes stay 100% vanilla.
    std::atomic<uint64_t> last_hard_offense_ms{0u};
    std::atomic<bool>     aiming_at_cop{false};
    std::atomic<bool>     aiming_at_innocent{false};

    AtomicEntityWindow<kAttackerRingSize> attackers{};
    AtomicEntityWindow<kThreatRingSize>   active_threats{};

    void reset() noexcept
    {
        initialized.store(false, std::memory_order_release);
        in_mission.store(false, std::memory_order_relaxed);
        in_cutscene.store(false, std::memory_order_relaxed);
        wanted_level.store(0, std::memory_order_relaxed);
        last_offense_ms.store(0u, std::memory_order_relaxed);
        last_hard_offense_ms.store(0u, std::memory_order_relaxed);
        aiming_at_cop.store(false, std::memory_order_relaxed);
        aiming_at_innocent.store(false, std::memory_order_relaxed);
        attackers.clear();
        active_threats.clear();
    }

    void record_hard_offense(uint64_t now_ms) noexcept
    {
        if (now_ms == 0u)
            return;
        last_hard_offense_ms.store(now_ms, std::memory_order_release);
        last_offense_ms.store(now_ms, std::memory_order_release);
    }

    bool is_bypassed(const PolicyConfigSnapshot& cfg) const noexcept
    {
        if (!cfg.enabled)
            return true;
        if (!initialized.load(std::memory_order_acquire))
            return true;
        if (in_cutscene.load(std::memory_order_relaxed))
            return true;
        if (cfg.disable_in_missions && in_mission.load(std::memory_order_relaxed))
            return true;
        if (cfg.protect_only_when_clean && wanted_level.load(std::memory_order_relaxed) > 0)
            return true;
        return false;
    }

    bool is_player_innocent(const PolicyConfigSnapshot& cfg, uint64_t now_ms) const noexcept
    {
        const uint64_t last_off = last_offense_ms.load(std::memory_order_acquire);
        if (last_off == 0u)
            return true;
        if (now_ms <= last_off)
            return false;
        return (now_ms - last_off) > cfg.offense_grace_ms;
    }

    bool has_recent_hard_offense(const PolicyConfigSnapshot& cfg, uint64_t now_ms) const noexcept
    {
        if (aiming_at_cop.load(std::memory_order_acquire))
            return true;
        const uint64_t last_hard = last_hard_offense_ms.load(std::memory_order_acquire);
        if (last_hard == 0u)
            return false;
        if (now_ms <= last_hard)
            return true;
        return (now_ms - last_hard) <= cfg.offense_grace_ms;
    }

    bool is_recent_attacker(const PolicyConfigSnapshot& cfg, uint64_t entity_key, uint64_t now_ms) const noexcept
    {
        return cfg.allow_self_defense && attackers.contains(entity_key, now_ms, cfg.self_defense_window_ms);
    }

    bool has_any_recent_attacker(const PolicyConfigSnapshot& cfg, uint64_t now_ms) const noexcept
    {
        return cfg.allow_self_defense && attackers.has_any(now_ms, cfg.self_defense_window_ms);
    }

    bool is_active_threat(const PolicyConfigSnapshot& cfg, uint64_t entity_key, uint64_t now_ms) const noexcept
    {
        return cfg.allow_good_samaritan && active_threats.contains(entity_key, now_ms, cfg.good_samaritan_window_ms);
    }

    bool has_any_active_threat(const PolicyConfigSnapshot& cfg, uint64_t now_ms) const noexcept
    {
        return cfg.allow_good_samaritan && active_threats.has_any(now_ms, cfg.good_samaritan_window_ms);
    }
};

enum class CrimeDecision : uint8_t {
    PassVanilla = 0,
    SuppressInnocent,
    SuppressSelfDefenseAttacker,
    SuppressSelfDefenseVictimless,
    SuppressGoodSamaritanThreat,
    SuppressGoodSamaritanVictimless,
};

// Evaluates CLawManager::SubmitCrime for a player-suspect report.
// Side effect: when a non-innocent player commits a crime against a non-attacker, non-threat victim
// (e.g. hitting a cop or innocent civilian), taints `last_hard_offense_ms` immediately so subsequent
// gunfire/BlamePed/InvCheck calls in the same incident also fall back 100% vanilla.
inline CrimeDecision evaluate_submit_crime(PolicyState& state,
                                           const PolicyConfigSnapshot& cfg,
                                           bool victimless,
                                           uint64_t victim_key,
                                           uint64_t now_ms) noexcept
{
    if (state.is_bypassed(cfg))
        return CrimeDecision::PassVanilla;

    // Hard boundary: aiming at a cop or recent hard offense (cop/civ hit, carjack, trespass, reckless ram)
    // immediately disables Good Samaritan suppression and forces 100% vanilla for any non-self-defense crime.
    const bool hard_offense = state.has_recent_hard_offense(cfg, now_ms);

    // 1. Self-defense check (unchanged from v1.3.0, plus strict cop-aim/hard-offense guard on victimless).
    if (!victimless && victim_key != 0u && state.is_recent_attacker(cfg, victim_key, now_ms))
        return CrimeDecision::SuppressSelfDefenseAttacker;
    if (victimless && !hard_offense && state.has_any_recent_attacker(cfg, now_ms))
        return CrimeDecision::SuppressSelfDefenseVictimless;

    // 2. Good Samaritan active-shooter defense:
    //    - Against a confirmed active shooter/attacker: suppress if no cop-aim/hard-offense taint.
    //    - Victimless (shots fired / disturbance while engaging an active shooter): suppress ONLY when
    //      an active threat is fresh, no hard offense occurred, and player is NOT aiming at a cop or civilian.
    if (!hard_offense) {
        if (!victimless && victim_key != 0u && state.is_active_threat(cfg, victim_key, now_ms))
            return CrimeDecision::SuppressGoodSamaritanThreat;
        if (victimless &&
            !state.aiming_at_innocent.load(std::memory_order_acquire) &&
            state.has_any_active_threat(cfg, now_ms))
            return CrimeDecision::SuppressGoodSamaritanVictimless;
    }

    // 3. Innocent bystander check: suppress ONLY when player committed no offense within grace window.
    if (!hard_offense && state.is_player_innocent(cfg, now_ms))
        return CrimeDecision::SuppressInnocent;

    // 4. Non-innocent crime against a real non-threat victim (cop or innocent civilian):
    //    taint hard_offense immediately so follow-up victimless/BlamePed/InvCheck calls also go vanilla.
    if (!victimless && victim_key != 0u) {
        state.record_hard_offense(now_ms);
    }
    return CrimeDecision::PassVanilla;
}

// Evaluates BlamePed_0301E610 and InvCheck_02F48E70 for the player ped.
inline CrimeDecision evaluate_blame_or_inv(const PolicyState& state,
                                           const PolicyConfigSnapshot& cfg,
                                           uint64_t now_ms) noexcept
{
    if (state.is_bypassed(cfg))
        return CrimeDecision::PassVanilla;

    const bool hard_offense = state.has_recent_hard_offense(cfg, now_ms);
    if (hard_offense)
        return CrimeDecision::PassVanilla;

    if (state.is_player_innocent(cfg, now_ms))
        return CrimeDecision::SuppressInnocent;

    if (state.has_any_recent_attacker(cfg, now_ms))
        return CrimeDecision::SuppressSelfDefenseVictimless;

    if (!state.aiming_at_innocent.load(std::memory_order_acquire) &&
        state.has_any_active_threat(cfg, now_ms))
        return CrimeDecision::SuppressGoodSamaritanVictimless;

    return CrimeDecision::PassVanilla;
}

} // namespace innocent_bystander
