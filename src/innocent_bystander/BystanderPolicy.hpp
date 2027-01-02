#pragma once

// BystanderPolicy.hpp — Pure C++20 lock-free state & decision policy for InnocentBystander v1.9.0.
// Zero Windows/VISE runtime dependencies so it compiles both inside InnocentBystander.asi and in
// standalone C++20 unit tests verifying all Good Samaritan, self-defense, pre-hit threat,
// player-provocation, disproportionate lethal bump-escalation, 0-star ambient cop loitering /
// personal-space confrontation suppression, and vanilla boundaries.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace innocent_bystander {

constexpr size_t kAttackerRingSize = 8u;
constexpr size_t kThreatRingSize   = 16u;
constexpr size_t kProvokedRingSize = 16u;

// Pause-aware active-gameplay clock (mirrors CriminalProfileRework.cpp):
// advances ONLY when unpaused (MISC::_GET_PAUSE_STATE_FLAGS == 0) with clamped per-tick dt
// so Pause Menu / Alt-Tab / OS sleep NEVER expires self-defense, Good Samaritan, or grace windows.
struct ActiveGameplayClock {
    static constexpr uint64_t kInitialPlayMs = 1000u;
    static constexpr uint64_t kMaxStepMs     = 250u;

    std::atomic<uint64_t> play_ms{kInitialPlayMs};
    uint64_t              last_wall_ms{0u};

    uint64_t now_ms() const noexcept
    {
        return play_ms.load(std::memory_order_acquire);
    }

    uint64_t tick(uint64_t wall_ms, bool paused) noexcept
    {
        if (last_wall_ms == 0u) {
            last_wall_ms = wall_ms;
            return now_ms();
        }
        const uint64_t dt = (wall_ms > last_wall_ms) ? (wall_ms - last_wall_ms) : 0u;
        last_wall_ms = wall_ms;
        if (!paused && dt > 0u) {
            const uint64_t clamped = (dt > kMaxStepMs) ? kMaxStepMs : dt;
            play_ms.fetch_add(clamped, std::memory_order_acq_rel);
        }
        return now_ms();
    }

    void reset_wall_anchor(uint64_t wall_ms = 0u) noexcept
    {
        last_wall_ms = wall_ms;
    }
};

// Unarmed LT ped-focus/greet safety: focusing a cop or civilian while unarmed MUST NOT be
// treated as a hostile weapon aim (which would trigger 45s hard_offense or player_provoked).
[[nodiscard]] inline constexpr bool should_treat_target_as_weapon_aim(bool player_is_armed) noexcept
{
    return player_is_armed;
}

// Pass 3 vehicle vandalism guard (v1.8.0): prevents false hard_offense taint when an NPC vehicle
// runs over the on-foot player (ragdolling body dents the car -> HasBeenDamagedRecently(vh, player_ped)),
// slams into the on-foot player's stationary unoccupied parked car (GTA VI credits last-driver
// player_ped as damager of the NPC vehicle), or slams into a stationary/slow occupied player car.
[[nodiscard]] inline constexpr bool should_taint_ped_vehicle_vandalism(
    bool player_in_veh,
    bool can_ram,
    bool player_ragdolling,
    bool veh_or_drv_hit_player,
    bool player_recent_weapon_offense,
    bool npc_hit_stationary_parked_player_veh = false) noexcept
{
    if (veh_or_drv_hit_player)
        return false;
    if (!player_in_veh) {
        if (player_recent_weapon_offense)
            return true;
        if (npc_hit_stationary_parked_player_veh)
            return false;
        return !player_ragdolling;
    }
    return can_ram || player_recent_weapon_offense;
}

// On-foot reciprocal vehicle collision guard (v1.8.0):
// GTA VI stamps player_ped into an NPC driver's DamageHistory both when the NPC car runs over
// the player on foot (ragdoll body impacting hood/windshield) AND when the NPC car slams into
// the player's unoccupied stationary parked car (owner/last-driver attribution). Returns true
// ONLY when the on-foot player has NO recent weapon/melee combat action and the NPC is inside
// a vehicle that either struck the player or collided with the player's stationary parked car.
[[nodiscard]] inline constexpr bool is_onfoot_reciprocal_vehicle_collision(
    bool  player_in_veh,
    bool  player_recent_combat_action,
    bool  npc_in_other_veh,
    bool  npc_veh_or_drv_hit_player,
    bool  npc_hit_stationary_parked_player_veh,
    bool  direct_parked_car_attr = false,
    float npc_peak_speed = 0.0f,
    float min_parked_hit_speed_mps = 2.0f) noexcept
{
    if (player_in_veh || player_recent_combat_action || !npc_in_other_veh)
        return false;
    if (npc_veh_or_drv_hit_player)
        return true;
    if (!npc_hit_stationary_parked_player_veh)
        return false;
    return direct_parked_car_attr || (npc_peak_speed >= min_parked_hit_speed_mps);
}

// Clamp player_veh damage lookback to the time since the player entered the vehicle so damage
// caused while the car was unoccupied (e.g. an NPC slamming the player's parked car into another
// vehicle before the player gets back in) never blames the player as a hard offense.
[[nodiscard]] inline constexpr int32_t compute_vehicle_damage_window_ms(
    uint64_t now_ms,
    uint64_t veh_entered_ms,
    int32_t  max_window_ms) noexcept
{
    if (max_window_ms <= 0 || veh_entered_ms == 0u || now_ms <= veh_entered_ms)
        return 0;
    const uint64_t elapsed = now_ms - veh_entered_ms;
    const uint64_t cap     = static_cast<uint64_t>(max_window_ms);
    return static_cast<int32_t>((elapsed < cap) ? elapsed : cap);
}

// Symmetric vehicle-vs-vehicle collision fault policy (v1.8.0):
// GTA VI marks BOTH vehicles (and seated drivers) as damaged by each other in a two-car collision,
// and under damage-scaling mods (e.g. ToughCar.asi) the NPC/driver can record damage from player_veh
// up to ~1s BEFORE player_veh records reciprocal DamageHistory. When an ambient NPC car rams a
// stationary OR moving player car cleanly without player weapon aggression, this identifies NPC fault
// so InnocentBystander never falsely taints 45s hard_offense / 30s player_provoked while keeping
// player-at-fault rams and drive-by shooting 100% vanilla.
[[nodiscard]] inline constexpr bool is_npc_at_fault_in_vehicle_collision(
    bool  mutual_hit_player_veh,
    bool  player_recent_weapon_offense,
    float player_peak_speed,
    float npc_peak_speed,
    float player_approach_dot,
    float npc_approach_dot,
    float parked_max_speed_mps = 2.0f,
    bool  physical_veh_contact = false) noexcept
{
    if ((!mutual_hit_player_veh && !physical_veh_contact) || player_recent_weapon_offense)
        return false;
    const bool player_rammed_npc =
        (player_peak_speed > (npc_peak_speed + 2.0f)) && (player_approach_dot > 0.55f);
    if (player_rammed_npc)
        return false;
    const bool player_crept_into_npc =
        (player_peak_speed >= 0.5f) && (player_approach_dot > 0.55f) && (player_peak_speed >= npc_peak_speed);
    if (player_crept_into_npc)
        return false;
    if (player_peak_speed < parked_max_speed_mps) {
        if (player_peak_speed < 0.5f && mutual_hit_player_veh &&
            (npc_peak_speed >= 0.5f || npc_approach_dot > 0.35f)) {
            return true;
        }
        return (npc_peak_speed >= 2.5f) && (npc_approach_dot > 0.35f);
    }
    return (npc_peak_speed >= 4.0f) &&
           (((npc_peak_speed >= (player_peak_speed + 1.5f)) && (npc_approach_dot > 0.35f)) ||
            ((npc_approach_dot > 0.55f) && (player_approach_dot < 0.25f)));
}

// Disproportionate lethal bump/low-speed-scrape escalation guard (v1.8.4):
// GTA VI records zero- or trivial-damage physics contacts (walking shoulder bumps, <3.5 m/s car
// door scrapes) in DamageHistory. When an uninjured ambient NPC (health >= max_health - 5) responds
// to such an accidental bump or low-speed car scrape by drawing/firing a lethal firearm at a
// non-combatant player, treat the NPC as an unprovoked lethal aggressor rather than tainting the
// player with 45s hard_offense. Preserves 100% vanilla blame for punches/shots/aim provocation,
// actual injuries (>5 HP lost), vehicle hits on on-foot pedestrians, >=3.5 m/s crashes, and
// unarmed fist-fights.
[[nodiscard]] inline constexpr bool is_disproportionate_lethal_bump_escalation(
    bool    npc_is_alive,
    bool    npc_armed_lethal_or_shooting,
    bool    player_recent_combat_action,
    bool    player_in_veh,
    float   player_veh_speed_mps,
    int32_t npc_health,
    int32_t npc_max_health,
    bool    npc_damaged_by_pveh,
    bool    npc_in_other_veh = false) noexcept
{
    if (!npc_is_alive || !npc_armed_lethal_or_shooting || player_recent_combat_action)
        return false;
    if (npc_max_health <= 0 || npc_health < (npc_max_health - 5))
        return false;
    if (!player_in_veh)
        return !npc_damaged_by_pveh;
    if (!(player_veh_speed_mps >= 0.0f && player_veh_speed_mps < 3.5f))
        return false;
    return npc_in_other_veh || !npc_damaged_by_pveh;
}

struct EntityTimeSlot {
    std::atomic<uint32_t> seq{0u};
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
            const uint32_t s = slot.seq.load(std::memory_order_relaxed);
            slot.seq.store(s + 1u, std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_release);
            slot.entity_ptr.store(0u, std::memory_order_relaxed);
            slot.last_seen_ms.store(0u, std::memory_order_relaxed);
            slot.seq.store(s + 2u, std::memory_order_release);
        }
    }

    void record(uint64_t entity_key, uint64_t now_ms) noexcept
    {
        if (entity_key == 0u || now_ms == 0u)
            return;

        // Refresh existing entry if already tracked (single-writer tick thread).
        for (auto& slot : slots_) {
            if (slot.entity_ptr.load(std::memory_order_relaxed) == entity_key) {
                const uint32_t s = slot.seq.load(std::memory_order_relaxed);
                slot.seq.store(s + 1u, std::memory_order_relaxed);
                std::atomic_thread_fence(std::memory_order_release);
                slot.last_seen_ms.store(now_ms, std::memory_order_relaxed);
                slot.seq.store(s + 2u, std::memory_order_release);
                return;
            }
        }

        const uint32_t idx = next_slot_.fetch_add(1u, std::memory_order_relaxed) % static_cast<uint32_t>(N);
        auto& slot = slots_[idx];
        const uint32_t s = slot.seq.load(std::memory_order_relaxed);
        slot.seq.store(s + 1u, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        slot.entity_ptr.store(entity_key, std::memory_order_relaxed);
        slot.last_seen_ms.store(now_ms, std::memory_order_relaxed);
        slot.seq.store(s + 2u, std::memory_order_release);
    }

    bool contains(uint64_t entity_key, uint64_t now_ms, uint64_t window_ms) const noexcept
    {
        if (entity_key == 0u || window_ms == 0u)
            return false;

        for (const auto& slot : slots_) {
            const uint32_t s1 = slot.seq.load(std::memory_order_acquire);
            if ((s1 & 1u) != 0u)
                continue;
            const uint64_t t = slot.last_seen_ms.load(std::memory_order_relaxed);
            const uint64_t ptr = slot.entity_ptr.load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            const uint32_t s2 = slot.seq.load(std::memory_order_relaxed);
            if (s1 != s2)
                continue;
            if (t == 0u || now_ms < t || (now_ms - t) > window_ms)
                continue;
            if (ptr == entity_key)
                return true;
        }
        return false;
    }

    bool has_any(uint64_t now_ms, uint64_t window_ms) const noexcept
    {
        if (window_ms == 0u)
            return false;

        for (const auto& slot : slots_) {
            const uint32_t s1 = slot.seq.load(std::memory_order_acquire);
            if ((s1 & 1u) != 0u)
                continue;
            const uint64_t t = slot.last_seen_ms.load(std::memory_order_relaxed);
            const uint64_t ptr = slot.entity_ptr.load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            const uint32_t s2 = slot.seq.load(std::memory_order_relaxed);
            if (s1 != s2)
                continue;
            if (t != 0u && now_ms >= t && (now_ms - t) <= window_ms && ptr != 0u)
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
            const uint32_t s1 = slot.seq.load(std::memory_order_acquire);
            if ((s1 & 1u) != 0u)
                continue;
            const uint64_t t = slot.last_seen_ms.load(std::memory_order_relaxed);
            const uint64_t ptr = slot.entity_ptr.load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            const uint32_t s2 = slot.seq.load(std::memory_order_relaxed);
            if (s1 != s2)
                continue;
            if (t != 0u && now_ms >= t && (now_ms - t) <= window_ms && ptr != 0u)
                ++count;
        }
        return count;
    }

private:
    std::atomic<uint32_t> next_slot_{0u};
    std::array<EntityTimeSlot, N> slots_{};
};

struct PolicyConfigSnapshot {
    bool     enabled                  = true;
    bool     protect_only_when_clean  = true;
    bool     disable_in_missions      = true;
    uint64_t offense_grace_ms         = 20000u;
    uint64_t hard_offense_grace_ms    = 45000u;
    bool     allow_self_defense         = true;
    bool     allow_pre_hit_self_defense = true;
    uint64_t self_defense_window_ms     = 15000u;
    uint64_t provoked_window_ms         = 30000u;
    uint64_t innocent_aim_guard_ms      = 10000u;
    bool     allow_good_samaritan         = true;
    uint64_t good_samaritan_window_ms     = 12000u;
    bool     suppress_ambient_cop_loiter  = true;
};

struct PolicyState {
    std::atomic<bool>     initialized{false};
    std::atomic<bool>     in_mission{false};
    std::atomic<bool>     in_cutscene{false};
    std::atomic<int32_t>  wanted_level{0};
    std::atomic<uint64_t> last_offense_ms{0u};
    // Pure player combat/weapon timestamp (shooting, melee, armed hostile aim ONLY).
    // Kept separate from last_offense_ms / last_hard_offense_ms so vehicle collisions never
    // self-pollute vehicle-fault or on-foot reciprocal-collision checks.
    std::atomic<uint64_t> last_combat_action_ms{0u};
    // Hard-offense taint (aiming at cop, damaging cop/innocent civilian, carjacking, trespassing,
    // reckless high-speed collision): immediately revokes Good Samaritan & bystander protection
    // for the offense grace window so cop/civilian hits and unrelated crimes stay 100% vanilla.
    std::atomic<uint64_t> last_hard_offense_ms{0u};
    std::atomic<bool>     aiming_at_cop{false};
    std::atomic<bool>     aiming_at_innocent{false};
    // Timestamp of last player weapon aim at an innocent non-attacker/non-threat NPC.
    // Closes the "aim at gang member A -> buddy B pulls a gun" loophole so buddy B is not
    // promoted as a brand-new pre-hit unprovoked aggressor.
    std::atomic<uint64_t> last_innocent_aim_ms{0u};

    AtomicEntityWindow<kAttackerRingSize> attackers{};
    AtomicEntityWindow<kThreatRingSize>   active_threats{};
    // Entities the player aimed at or damaged FIRST while they were not already attackers/threats.
    // Prevents NPCs defending themselves against a player who started the confrontation from ever
    // being treated as unprovoked pre-hit aggressors.
    AtomicEntityWindow<kProvokedRingSize> player_provoked{};

    void clear_transient_combat() noexcept
    {
        last_offense_ms.store(0u, std::memory_order_relaxed);
        last_combat_action_ms.store(0u, std::memory_order_relaxed);
        last_hard_offense_ms.store(0u, std::memory_order_relaxed);
        aiming_at_cop.store(false, std::memory_order_relaxed);
        aiming_at_innocent.store(false, std::memory_order_relaxed);
        last_innocent_aim_ms.store(0u, std::memory_order_relaxed);
        attackers.clear();
        active_threats.clear();
        player_provoked.clear();
    }

    void reset() noexcept
    {
        initialized.store(false, std::memory_order_release);
        in_mission.store(false, std::memory_order_relaxed);
        in_cutscene.store(false, std::memory_order_relaxed);
        wanted_level.store(0, std::memory_order_relaxed);
        clear_transient_combat();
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
        const uint64_t grace_ms = (cfg.hard_offense_grace_ms > cfg.offense_grace_ms)
                                      ? cfg.hard_offense_grace_ms
                                      : cfg.offense_grace_ms;
        return (now_ms - last_hard) <= grace_ms;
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

    bool is_player_provoked(const PolicyConfigSnapshot& cfg, uint64_t entity_key, uint64_t now_ms) const noexcept
    {
        return entity_key != 0u && player_provoked.contains(entity_key, now_ms, cfg.provoked_window_ms);
    }

    bool has_recent_innocent_aim(const PolicyConfigSnapshot& cfg, uint64_t now_ms) const noexcept
    {
        if (cfg.innocent_aim_guard_ms == 0u)
            return false;
        const uint64_t last_aim = last_innocent_aim_ms.load(std::memory_order_acquire);
        if (last_aim == 0u)
            return false;
        if (now_ms <= last_aim)
            return true;
        return (now_ms - last_aim) <= cfg.innocent_aim_guard_ms;
    }

    // Strict unprovoked pre-hit aggressor gate (e.g. street mugger pulling/aiming a gun at a clean
    // player before landing the first bullet). Rejects provoked NPCs, wanted/mission/cutscene states,
    // recent aim-at-innocent (closing aim-at-A -> buddy-B retaliation), and any recent hard offense
    // so starting a fight NEVER grants free self-defense or defenders.
    // Also requires either the player is still innocent (has not yet fired/swung) OR this entity
    // was ALREADY recorded as an attacker (so reactive security guards/bystanders aiming after the
    // player shoots back are never misclassified as new unprovoked aggressors).
    bool can_record_pre_hit_aggressor(const PolicyConfigSnapshot& cfg,
                                      uint64_t entity_key,
                                      uint64_t now_ms) const noexcept
    {
        if (!cfg.allow_self_defense || !cfg.allow_pre_hit_self_defense)
            return false;
        if (entity_key == 0u || is_bypassed(cfg))
            return false;
        if (has_recent_hard_offense(cfg, now_ms))
            return false;
        if (is_player_provoked(cfg, entity_key, now_ms))
            return false;
        const bool already_attacker = is_recent_attacker(cfg, entity_key, now_ms);
        if (!already_attacker && has_recent_innocent_aim(cfg, now_ms))
            return false;
        if (!is_player_innocent(cfg, now_ms) && !already_attacker)
            return false;
        return true;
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

// Verified GTA VI JOAAT direct violent / property / theft crime hashes that must NEVER be
// suppressed as an innocent bystander (nor as victimless self-defense/Good Samaritan gunfire).
inline constexpr bool is_direct_crime_hash(uint32_t crime_hash) noexcept
{
    switch (crime_hash) {
        case 0xE28ECE7Eu: // CRIME_MURDER
        case 0x123B539Fu: // CRIME_ATTEMPTED_MURDER
        case 0xF9E7ECE4u: // CRIME_VANDALISM_VEHICLE
        case 0x80FDC759u: // CRIME_VANDALISM
        case 0x0BADC882u: // CRIME_ASSAULT
        case 0xD7466D7Cu: // CRIME_ASSAULT_LAW
        case 0xE926F6F0u: // CRIME_ASSAULT_PED
        case 0x23D4CC22u: // CRIME_ASSAULT_DEADLY
        case 0x7797FCE7u: // CRIME_MURDER_LAW
        case 0x317C0D22u: // CRIME_MURDER_PED
        case 0xB9D882C7u: // CRIME_VEHICULAR_HOMICIDE
        case 0xFF0A3CC4u: // CRIME_HIT_AND_RUN
        case 0xEEE7864Bu: // CRIME_GRAND_THEFT_AUTO
        case 0x5A222674u: // CRIME_CARJACKING
        case 0xA3BEDE4Cu: // CRIME_ROBBERY
        case 0x68134DC7u: // CRIME_ARSON
        case 0x3EBA7A37u: // CRIME_EXPLOSION
        case 0x533B003Du: // CRIME_PROPERTY_DESTRUCTION
        case 0xFEF47DA9u: // CRIME_RUN_OVER_PED
        case 0x8CF7A919u: // CRIME_PED_STRIKE
        case 0x29F4C455u: // CRIME_BATTERY
        case 0x52CFDFEBu: // CRIME_VEHICLE_DAMAGE
            return true;
        default:
            return false;
    }
}

// Evaluates CLawManager::SubmitCrime for a player-suspect report.
// Side effect: whenever a report names a real non-attacker, non-threat victim (even on Frame 0
// before the next 60 Hz script tick!) OR is a direct violent/property crime, immediately taints
// `last_hard_offense_ms` and passes 100% vanilla so delayed witness reports, follow-up victimless
// gunfire, BlamePed, and InvCheck also stay 100% vanilla.
inline CrimeDecision evaluate_submit_crime(PolicyState& state,
                                           const PolicyConfigSnapshot& cfg,
                                           bool victimless,
                                           uint64_t victim_key,
                                           uint64_t now_ms,
                                           uint32_t crime_hash = 0u) noexcept
{
    if (state.is_bypassed(cfg))
        return CrimeDecision::PassVanilla;

    // Hard boundary: aiming at a cop or recent hard offense (cop/civ hit, vehicle vandalism,
    // carjack, trespass, reckless ram) immediately disables Good Samaritan & bystander protection
    // for the full hard_offense_grace_ms window (covering delayed witness reports).
    const bool hard_offense = state.has_recent_hard_offense(cfg, now_ms);
    const bool direct_crime = is_direct_crime_hash(crime_hash);

    // 1. Self-defense check (against confirmed attacker ped/vehicle/driver, or victimless non-direct
    //    gunshots while actively defending with no hard-offense taint).
    if (!victimless && victim_key != 0u && state.is_recent_attacker(cfg, victim_key, now_ms))
        return CrimeDecision::SuppressSelfDefenseAttacker;
    if (victimless && !direct_crime && !hard_offense && state.has_any_recent_attacker(cfg, now_ms))
        return CrimeDecision::SuppressSelfDefenseVictimless;

    // 2. Good Samaritan active-shooter defense:
    //    - Against a confirmed active shooter/attacker: suppress if no cop-aim/hard-offense taint.
    //    - Victimless (shots fired / disturbance while engaging an active shooter): suppress ONLY when
    //      not a direct violent/property crime, an active threat is fresh, no hard offense occurred,
    //      and player is NOT aiming at a cop or civilian.
    if (!hard_offense) {
        if (!victimless && victim_key != 0u && state.is_active_threat(cfg, victim_key, now_ms))
            return CrimeDecision::SuppressGoodSamaritanThreat;
        if (victimless &&
            !direct_crime &&
            !state.aiming_at_innocent.load(std::memory_order_acquire) &&
            state.has_any_active_threat(cfg, now_ms))
            return CrimeDecision::SuppressGoodSamaritanVictimless;
    }

    // 3. Direct crime / real non-attacker, non-threat victim gate (runs BEFORE SuppressInnocent!):
    //    Never suppress real crimes against non-threat victims (murder, attempted murder, stealth kill,
    //    throwable, melee, <14 m/s vehicle strike, vehicle vandalism, or delayed witness report after
    //    corpse despawn). Taint hard_offense immediately so follow-up calls stay 100% vanilla.
    if (!victimless || direct_crime) {
        state.record_hard_offense(now_ms);
        return CrimeDecision::PassVanilla;
    }

    // 4. Genuine innocent bystander check: strictly victimless, non-direct reports when clean.
    if (!hard_offense && state.is_player_innocent(cfg, now_ms))
        return CrimeDecision::SuppressInnocent;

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

// Evaluates whether 0-star ambient cop loitering (CLoiteringTracker / CRIME_LOITERING 0x6629D2F4)
// and cop-on-player personal-space/move-along agitation (AgitFilter_01F9A8E0) should be suppressed.
// Strictly preserves 100% vanilla behavior when wanted > 0, in missions/cutscenes, aiming at a cop
// or innocent civilian, trespassing (tick_trespass -> hard_offense; 0x009B0950 is never hooked),
// committing any hard offense, or engaging in unprovoked combat.
inline bool evaluate_ambient_cop_loiter(const PolicyState& state,
                                        const PolicyConfigSnapshot& cfg,
                                        uint64_t now_ms) noexcept
{
    if (!cfg.suppress_ambient_cop_loiter)
        return false;
    if (state.is_bypassed(cfg))
        return false;
    if (state.wanted_level.load(std::memory_order_relaxed) > 0)
        return false;
    if (state.has_recent_hard_offense(cfg, now_ms))
        return false;
    if (state.aiming_at_innocent.load(std::memory_order_acquire) ||
        state.has_recent_innocent_aim(cfg, now_ms))
        return false;
    if (state.is_player_innocent(cfg, now_ms))
        return true;
    if (state.has_any_recent_attacker(cfg, now_ms))
        return true;
    if (state.has_any_active_threat(cfg, now_ms))
        return true;
    return false;
}

} // namespace innocent_bystander
