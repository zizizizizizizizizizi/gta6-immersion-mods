#pragma once
// ProfilePolicy.hpp — Pure C++20 Realistic Police-Knowledge Criminal Profile Policy (v2.0.0).
// Zero Windows/VISE runtime dependencies so it compiles both inside CriminalProfileRework.asi
// and in standalone C++20 unit tests verifying police-knowledge gating, pending witness/mask
// escrow state machine, prop/petty/gravestone suppression, InnocentBystander v1.6.0 state
// parsing, self-defense / Good Samaritan rules, and non-silly positive/recovery bounds.
//
// Core invariant:
//   A Criminal Profile reflects what Law Enforcement / the public actually knows and attributes
//   to Jason or Lucia — NEVER omniscient sky-karma, NEVER petty non-criminal prop mischief
//   (e.g. kicking a gravestone), and NEVER legitimate self-defense.
//
// Binary-verified GTA VI 1.0.2.1 Temperament pipeline:
//   AddTemperamentEvent (0x028493D0) -> ApplyTemperamentDelta (0x02848910)
//     -> TransformEventDelta (0x02848CB0, sole caller 0x02848A1E)
//     -> ScalePartnerDelta (0x02848E80) * Mult_05CD0820 (0x05CD0820)
//     -> [CStoryCharacter+0x144] update (only eventFlags & 0x04 can break Level 2 floor)
//     -> vcvttss2si edx, xmm6 -> NotifyTemperamentHUD (0x05B679B0, sole caller 0x02848CA1)

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace criminal_profile_rework {

inline constexpr size_t   kMaxTrackedTargets      = 32u;
inline constexpr size_t   kMaxIbHandles           = 16u;
inline constexpr size_t   kMaxPettyIgnoreHashes   = 32u;
inline constexpr size_t   kMaxEscrowEntries       = 16u;
inline constexpr uint32_t kSilentEventHash        = 0x943FC5F5u;
inline constexpr uint32_t kEventFlagSevere        = 0x04u; // Psycho-floor-breaker (0x02848BDE)
inline constexpr uint32_t kTagCatPedAppearance    = 0x002F77D9u; // joaat("pedappearance")
inline constexpr uint32_t kOutfitFaceConcealed    = 0x9C5D9C90u; // joaat("face_concealed")
inline constexpr uint32_t kRecognitionKnown       = 3u;
inline constexpr uint32_t kTempConditionIrredeem  = 3u;
inline constexpr int32_t  kTempLevelHardened      = 5;
inline constexpr float    kMinScale               = 0.00f;
inline constexpr float    kMaxPenaltyScale        = 3.00f;
inline constexpr float    kMaxProGainScale        = 5.00f;
inline constexpr float    kMaxGoodSamaritanDelta  = 10.00f;
inline constexpr uint64_t kMaskedEscapeGraceMs    = 3000u;
inline constexpr uint64_t kIbStateFreshMs         = 4500u;
inline constexpr float    kLawSightRecentSec      = 3.0f;
inline constexpr float    kUnmaskSightRecentSec   = 2.5f;

struct HandleKey {
    uint64_t lo = 0u;
    uint64_t hi = 0u;

    constexpr bool valid() const noexcept { return lo != 0u || hi != 0u; }
    constexpr bool operator==(const HandleKey&) const noexcept = default;
};

enum class TargetEntityKind : uint8_t {
    None = 0,
    Ped,
    Object,
    Vehicle,
    Other,
};

struct TargetContext {
    uint64_t handle_lo          = 0u;
    uint64_t handle_hi          = 0u;
    uint64_t last_seen_ms       = 0u;
    bool     is_human           = true;
    bool     is_cop             = false;
    bool     is_armed_lethal    = false;
    bool     is_in_combat       = false;
    bool     is_shooting        = false;
    bool     is_fleeing         = false;
    bool     is_cuffed          = false;
    bool     is_incapacitated   = false;
    bool     is_dead_or_dying   = false;
    bool     is_recent_attacker = false;
    bool     is_active_threat   = false;
    bool     is_hostile_rel     = false;
    bool     is_ib_aggressor    = false;
    bool     is_ib_provoked     = false;
    bool     was_damaged_by_player = false;
};

// Parsed snapshot of InnocentBystander.asi v1.6.0 deferred vise.events "innocent_bystander:state".
struct BystanderStateSnapshot {
    uint64_t timestamp_ms    = 0u;
    bool     received        = false;
    bool     clean_victim    = false;
    bool     hard_offense    = false;
    int32_t  wanted          = 0;
    bool     in_mission      = false;
    uint32_t aggressor_count = 0u;
    uint32_t provoked_count  = 0u;
    std::array<HandleKey, kMaxIbHandles> aggressors{};
    std::array<HandleKey, kMaxIbHandles> provoked{};

    bool is_fresh(uint64_t now_ms) const noexcept
    {
        return received && timestamp_ms != 0u && now_ms >= timestamp_ms &&
               (now_ms - timestamp_ms) <= kIbStateFreshMs;
    }

    bool has_aggressor(uint64_t lo, uint64_t hi) const noexcept
    {
        if (lo == 0u && hi == 0u) return false;
        const uint32_t n = std::min<uint32_t>(aggressor_count, static_cast<uint32_t>(kMaxIbHandles));
        for (uint32_t i = 0u; i < n; ++i) {
            if (aggressors[i].lo == lo && aggressors[i].hi == hi) return true;
        }
        return false;
    }

    bool has_provoked(uint64_t lo, uint64_t hi) const noexcept
    {
        if (lo == 0u && hi == 0u) return false;
        const uint32_t n = std::min<uint32_t>(provoked_count, static_cast<uint32_t>(kMaxIbHandles));
        for (uint32_t i = 0u; i < n; ++i) {
            if (provoked[i].lo == lo && provoked[i].hi == hi) return true;
        }
        return false;
    }
};

// Inverse of InnocentBystander.cpp format_handle_hex32 (32 hex chars -> little-endian 16-byte handle).
inline bool parse_handle_hex32(std::string_view hex, HandleKey& out) noexcept
{
    if (hex.size() != 32u) return false;
    auto nibble = [](char c) noexcept -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    uint8_t raw[16] = {};
    for (size_t i = 0u; i < 16u; ++i) {
        const int hi_n = nibble(hex[i * 2u]);
        const int lo_n = nibble(hex[i * 2u + 1u]);
        if (hi_n < 0 || lo_n < 0) return false;
        raw[i] = static_cast<uint8_t>((hi_n << 4) | lo_n);
    }
    std::memcpy(&out.lo, raw, 8u);
    std::memcpy(&out.hi, raw + 8u, 8u);
    return out.valid();
}

// Zero-allocation bounds-checked parser for InnocentBystander.asi v1.6.0 "innocent_bystander:state" JSON:
//   {"clean_victim":true,"hard_offense":false,"wanted":0,"in_mission":false,"aggressors":["..."],"provoked":["..."]}
inline bool parse_bystander_state_json(std::string_view json, uint64_t now_ms, BystanderStateSnapshot& out) noexcept
{
    out = {};
    if (json.empty() || json.size() > 8192u) return false;

    auto skip_ws = [&](size_t& p) noexcept {
        while (p < json.size() && (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n')) {
            ++p;
        }
    };

    auto find_field = [&](std::string_view key, size_t& val_pos) noexcept -> bool {
        // Search for `"key"` followed by optional whitespace and `:`
        size_t pos = 0u;
        while (pos < json.size()) {
            const size_t q1 = json.find('"', pos);
            if (q1 == std::string_view::npos) return false;
            const size_t q2 = json.find('"', q1 + 1u);
            if (q2 == std::string_view::npos) return false;
            const std::string_view tok = json.substr(q1 + 1u, q2 - q1 - 1u);
            size_t after = q2 + 1u;
            skip_ws(after);
            if (tok == key && after < json.size() && json[after] == ':') {
                ++after;
                skip_ws(after);
                val_pos = after;
                return true;
            }
            pos = q2 + 1u;
        }
        return false;
    };

    auto parse_bool_field = [&](std::string_view key, bool& dst) noexcept -> bool {
        size_t p = 0u;
        if (!find_field(key, p)) return false;
        if (json.substr(p, 4u) == "true")  { dst = true;  return true; }
        if (json.substr(p, 5u) == "false") { dst = false; return true; }
        return false;
    };

    auto parse_i32_field = [&](std::string_view key, int32_t& dst) noexcept -> bool {
        size_t p = 0u;
        if (!find_field(key, p) || p >= json.size()) return false;
        bool neg = false;
        if (json[p] == '-') { neg = true; ++p; }
        if (p >= json.size() || json[p] < '0' || json[p] > '9') return false;
        int64_t acc = 0;
        while (p < json.size() && json[p] >= '0' && json[p] <= '9') {
            acc = acc * 10 + (json[p] - '0');
            if (acc > 1000000) acc = 1000000;
            ++p;
        }
        dst = static_cast<int32_t>(neg ? -acc : acc);
        return true;
    };

    auto parse_handle_array = [&](std::string_view key,
                                  std::array<HandleKey, kMaxIbHandles>& arr,
                                  uint32_t& count) noexcept {
        count = 0u;
        size_t p = 0u;
        if (!find_field(key, p) || p >= json.size() || json[p] != '[') return;
        ++p;
        while (p < json.size()) {
            skip_ws(p);
            if (p >= json.size() || json[p] == ']') break;
            if (json[p] == ',') { ++p; continue; }
            if (json[p] != '"') {
                // Skip unexpected token up to comma or closing bracket
                while (p < json.size() && json[p] != ',' && json[p] != ']') ++p;
                continue;
            }
            const size_t q2 = json.find('"', p + 1u);
            if (q2 == std::string_view::npos) break;
            const std::string_view elem = json.substr(p + 1u, q2 - p - 1u);
            HandleKey hk{};
            if (count < kMaxIbHandles && parse_handle_hex32(elem, hk)) {
                arr[count++] = hk;
            }
            p = q2 + 1u;
        }
    };

    bool ib_enabled = true;
    if (parse_bool_field("enabled", ib_enabled) && !ib_enabled) {
        // InnocentBystander explicitly toggled OFF: clear cached snapshot so CPR immediately
        // falls back to standalone read-only damager tracking instead of reading stale flags.
        out = {};
        return true;
    }

    bool cv = false, ho = false;
    if (!parse_bool_field("clean_victim", cv) || !parse_bool_field("hard_offense", ho)) {
        return false;
    }
    out.clean_victim = cv;
    out.hard_offense = ho;
    (void)parse_i32_field("wanted", out.wanted);
    (void)parse_bool_field("in_mission", out.in_mission);
    parse_handle_array("aggressors", out.aggressors, out.aggressor_count);
    parse_handle_array("provoked", out.provoked, out.provoked_count);
    out.timestamp_ms = now_ms;
    out.received     = true;
    return true;
}

struct WorldContextSnapshot {
    uint64_t timestamp_ms             = 0u;
    bool     world_ready              = false;
    bool     in_mission               = true;  // Fail-closed until script tick proves freeroam
    bool     in_cutscene              = true;

    // Live law-enforcement knowledge, witness & mask/recognition state
    int32_t  wanted_level             = 0;
    int32_t  wanted_score             = 0;
    int32_t  min_wanted_score_5s      = 0;
    bool     witnesses_active         = false;
    bool     are_any_law_peds_aware   = false;
    bool     is_law_incident_active   = false;
    bool     has_law_lost_track       = true;
    int32_t  evasion_state            = 0;     // 1 = spotted/evading, 3 = lost/cooldown, 0 = none
    float    time_since_last_seen     = 999.0f;
    bool     player_face_concealed    = false; // PED::_IS_PED_WEARING_ITEM_WITH_TAG(0x002F77D9, 0x9C5D9C90)
    bool     law_identity_known       = false; // True personal face identity known (binary-verified face-exposure latch + APPEARANCE 0x00746F50)
    bool     nearby_cop_present       = false; // Living cop within scan radius
    bool     nearby_civilian_witness  = false; // Living non-hostile human within scan radius

    // Player combat & vehicle state
    bool     in_vehicle               = false;
    bool     is_driver                = false;
    bool     vehicle_collided_recently = false;
    float    vehicle_speed_mps        = 0.0f;
    bool     accelerating_hard        = false;
    bool     weapon_unarmed           = false; // Strictly unarmed/fists (!IS_PED_ARMED(7))
    bool     weapon_nonlethal_or_melee = false;
    bool     player_shooting          = false;
    bool     player_in_melee          = false;
    uint32_t recent_accident_bumps    = 0u;
    uint32_t recent_cop_kills         = 0u;

    // Unified InnocentBystander v1.6.0 truth
    bool     ib_state_fresh           = false;
    bool     ib_clean_victim          = false;
    bool     ib_hard_offense          = false;

    // Good Samaritan +Pro eligibility (cooldown ready)
    bool     good_samaritan_pro_ready = false;

    uint32_t target_count             = 0u;
    std::array<TargetContext, kMaxTrackedTargets> targets{};

    const TargetContext* find_target(uint64_t lo, uint64_t hi) const noexcept
    {
        if (lo == 0u && hi == 0u) return nullptr;
        const uint32_t n = std::min<uint32_t>(target_count, static_cast<uint32_t>(kMaxTrackedTargets));
        for (uint32_t i = 0u; i < n; ++i) {
            if (targets[i].handle_lo == lo && targets[i].handle_hi == hi) {
                return &targets[i];
            }
        }
        return nullptr;
    }

    // Strict fallback ONLY when r8 is null and player is a clean victim engaging a tracked aggressor.
    const TargetContext* find_recent_damaged_aggressor() const noexcept
    {
        if (!ib_state_fresh || !ib_clean_victim || ib_hard_offense) return nullptr;
        const uint32_t n = std::min<uint32_t>(target_count, static_cast<uint32_t>(kMaxTrackedTargets));
        for (uint32_t i = 0u; i < n; ++i) {
            const auto& t = targets[i];
            if (t.is_human && !t.is_cop && !t.is_ib_provoked &&
                t.was_damaged_by_player && (t.is_ib_aggressor || t.is_recent_attacker)) {
                return &t;
            }
        }
        return nullptr;
    }
};

struct ProfileReworkConfig {
    bool     enabled                        = true;
    bool     rework_in_missions             = false;

    // Core realism switches
    bool     require_police_knowledge       = true;
    bool     honor_mask_identity            = true;

    // Absurd / Petty / Prop filter
    bool     suppress_prop_and_petty_events = true;
    float    petty_max_delta                = 2.5f;
    uint32_t petty_ignore_count             = 0u;
    std::array<uint32_t, kMaxPettyIgnoreHashes> petty_ignore_hashes{};

    // Escrow windows (ms)
    uint32_t witness_confirm_window_ms      = 15000u;
    uint32_t witness_clear_grace_ms         = 3000u;
    uint32_t masked_pending_ttl_ms          = 180000u;

    // Police-known severity scaling
    float    police_known_crime_scale       = 1.00f;
    float    witnessed_nonlethal_brawl_scale = 0.35f;
    float    vulnerable_execution_scale     = 1.25f;
    float    cop_mayhem_violent_scale       = 1.35f;

    // Self-defense & unintentional vehicle bumps
    bool     self_defense_suppress          = true;
    bool     suppress_minor_accidents       = true;
    float    accidental_bump_max_mps        = 14.0f;
    uint32_t accident_max_repeats           = 1u;

    // Non-silly positive & passive cooling recovery
    float    pro_gain_scale                 = 1.00f;
    float    clean_record_recovery_per_min  = 1.50f;
    uint32_t clean_record_cooldown_sec      = 180u;
    bool     enable_good_samaritan_pro      = true;
    float    good_samaritan_pro_delta       = 2.00f;

    bool is_petty_ignore_hash(uint32_t h) const noexcept
    {
        if (h == 0u) return false;
        const uint32_t n = std::min<uint32_t>(petty_ignore_count, static_cast<uint32_t>(kMaxPettyIgnoreHashes));
        for (uint32_t i = 0u; i < n; ++i) {
            if (petty_ignore_hashes[i] == h) return true;
        }
        return false;
    }
};

enum class ProfileVerdict : uint8_t {
    PassVanilla = 0,
    SkippedMission,
    SkippedCutscene,
    SuppressPropOrPetty,
    SuppressUnseenAnimal,
    SuppressSelfDefense,
    SuppressAccident,
    AwardGoodSamaritanPro,
    EscrowWitnessPending,
    EscrowMaskedPending,
    CommitPoliceKnownCrime,
    CommitPoliceKnownBrawl,
    CommitPoliceKnownVulnerable,
    CommitPoliceKnownCopMayhem,
    PassPositivePro,
};

struct ProfileDecision {
    ProfileVerdict verdict        = ProfileVerdict::PassVanilla;
    float          out_delta      = 0.0f;  // Immediate return value from TransformEventDelta
    float          escrow_delta   = 0.0f;  // Severity-scaled delta stored when escrowing
    int32_t        hud_sign       = 0;     // +1 Pro, -1 Violent, 0 Suppressed
    bool           suppress_hud   = false; // Suppress NotifyTemperamentHUD (ALWAYS true when 0.0 / escrowed)
    bool           award_gs_pro   = false; // Signal cooldown/handle latch for Good Samaritan +Pro
};

struct HudOverrideResult {
    bool     should_invoke  = true;
    int32_t  out_int_delta  = 0;
    uint32_t out_event_hash = 0u;
};

// Pure HUD notification gate inside NotifyTemperamentHUD (0x05B679B0).
// Invariant: NEVER force a Violent HUD icon on 0.0 / suppressed / escrowed / sub-1.0 events!
inline HudOverrideResult resolve_hud_notification(int32_t vanilla_int_delta,
                                                  uint32_t vanilla_event_hash,
                                                  bool has_override,
                                                  bool suppress_hud,
                                                  bool is_active_protagonist = true) noexcept
{
    HudOverrideResult out{};
    out.out_int_delta  = vanilla_int_delta;
    out.out_event_hash = vanilla_event_hash;

    if (!is_active_protagonist) {
        out.should_invoke = (vanilla_int_delta != 0 && vanilla_event_hash != kSilentEventHash);
        return out;
    }

    if (has_override && suppress_hud) {
        out.should_invoke = false;
        out.out_int_delta = 0;
        return out;
    }

    out.should_invoke = (vanilla_int_delta != 0 && vanilla_event_hash != kSilentEventHash);
    return out;
}

// Merge live synchronous AddTemperamentEvent target query with recent 8 Hz cached target.
// Live death/cuffed/cop/human/fleeing states are authoritative, while aggressor/threat/provoked
// flags remain latched across the lethal frame (when a mugger drops their weapon on death).
inline TargetContext merge_live_and_cached_target(const TargetContext& live,
                                                  const TargetContext* cached) noexcept
{
    TargetContext merged = live;
    if (cached != nullptr &&
        cached->handle_lo == live.handle_lo &&
        cached->handle_hi == live.handle_hi) {
        merged.is_armed_lethal       = live.is_armed_lethal       || cached->is_armed_lethal;
        merged.is_in_combat          = live.is_in_combat          || cached->is_in_combat;
        merged.is_shooting           = live.is_shooting           || cached->is_shooting;
        merged.is_recent_attacker    = live.is_recent_attacker    || cached->is_recent_attacker;
        merged.is_active_threat      = live.is_active_threat      || cached->is_active_threat;
        merged.is_ib_aggressor       = live.is_ib_aggressor       || cached->is_ib_aggressor;
        merged.is_ib_provoked        = live.is_ib_provoked        || cached->is_ib_provoked;
        merged.was_damaged_by_player = live.was_damaged_by_player || cached->was_damaged_by_player;
    }
    return merged;
}

// Binary-verified law visual line-of-sight check:
//   - LAW::_ARE_ANY_LAW_PEDS_AWARE_OF_PED (0x003F1440) checks incident assignment, NOT visual LOS,
//     so it belongs in does_police_know_now() / law_active, NEVER here (otherwise unmasking out of
//     sight while cops search would falsely commit MaskedPending).
//   - LAW::_HAS_LAW_LOST_TRACK_OF_PED (0x020A1560) returns false when wanted==0, and [incident+0xACC0]
//     (time_since_last_seen) is zeroed to 0.0f in evasion_state 0/1 and only increments > 0.0f in
//     evasion_state == 3 (lost/evading).
inline bool is_cop_actively_seeing_player(const WorldContextSnapshot& snap, float max_seen_sec) noexcept
{
    if (!snap.is_law_incident_active) return false;
    if (snap.evasion_state == 1) return true; // Binary-verified active visual LOS (0x02F4E207 -> 0x051AD1B0)
    return snap.evasion_state == 3 &&
           std::isfinite(snap.time_since_last_seen) &&
           snap.time_since_last_seen > 0.0f &&
           snap.time_since_last_seen <= max_seen_sec;
}

// Binary-verified GTA VI 1.0.2.1 face-identity recognition state machine:
//   - LAW::_GET_RECOGNITION_STATE_FOR_PED_IDENTITY (0x03014350) matches clothing/outfit slots
//     (+0x20/+0x24 = 0.6f) and NEVER inspects [desc+0x31] (face_concealed), so it returns 3
//     immediately during a masked crime simply because your shirt/pants match the masked suspect.
//   - LAW::_GET_RECOGNITION_STATE_FOR_PED_APPEARANCE (0x00746F50) inspects face/head (+0x00/+0x04)
//     and [desc+0x31] (face_concealed), returning 3 for either an unmasked face match OR wearing
//     the same mask item (+0x08), and 1 when a masked suspect unmasks out of sight.
// Therefore true personal identity is known iff:
//   (a) police ALREADY saw the player's unmasked face during this active law incident
//       (prev_exposed == true — slapping on a mask mid-chase does NOT erase identity), OR
//   (b) player is currently UNMASKED (!face_concealed) AND either cops actively have visual LOS
//       (cop_has_sight) OR the engine's face-recognition table matches their unmasked face
//       (raw_appearance_known == true while law is active).
// Resets cleanly to false as soon as the law incident clears completely.
inline bool update_incident_face_exposed(bool prev_exposed,
                                         bool face_concealed,
                                         bool raw_appearance_known,
                                         int32_t wanted_level,
                                         bool law_incident_active,
                                         bool any_law_aware,
                                         bool cop_has_sight) noexcept
{
    const bool law_active = (wanted_level > 0) || law_incident_active || any_law_aware;
    if (!law_active) return false;
    if (prev_exposed) return true;
    return !face_concealed && (cop_has_sight || raw_appearance_known);
}

inline bool does_police_know_now(const WorldContextSnapshot& snap) noexcept
{
    if (snap.wanted_level > 0) return true;
    if (snap.wanted_score > snap.min_wanted_score_5s && snap.wanted_score > 0) return true;
    if (snap.are_any_law_peds_aware) return true;
    return is_cop_actively_seeing_player(snap, kLawSightRecentSec);
}

inline void compute_police_known_severity(float vanilla_delta,
                                          const TargetContext* tgt,
                                          const WorldContextSnapshot& snap,
                                          const ProfileReworkConfig& cfg,
                                          ProfileVerdict& out_verdict,
                                          float& out_delta) noexcept
{
    if (tgt != nullptr) {
        const bool is_legit_threat =
            tgt->is_ib_aggressor ||
            tgt->is_recent_attacker ||
            tgt->is_active_threat ||
            (!tgt->is_human && (tgt->is_in_combat || tgt->is_recent_attacker || tgt->is_hostile_rel));

        const bool is_vulnerable_civ =
            tgt->is_human && !tgt->is_cop && !tgt->is_armed_lethal && !is_legit_threat &&
            (tgt->is_cuffed || tgt->is_fleeing || (tgt->is_incapacitated && tgt->is_dead_or_dying));
        const bool is_downed_cop =
            tgt->is_cop && !tgt->is_shooting && (tgt->is_incapacitated || tgt->is_cuffed);
        const bool is_domestic_animal_known =
            !tgt->is_human && !is_legit_threat;

        if (is_vulnerable_civ || is_downed_cop || is_domestic_animal_known) {
            const float scale = std::clamp(cfg.vulnerable_execution_scale, 0.50f, kMaxPenaltyScale);
            const float scaled = vanilla_delta * scale;
            out_verdict = ProfileVerdict::CommitPoliceKnownVulnerable;
            out_delta   = std::isfinite(scaled) ? scaled : vanilla_delta;
            return;
        }

        if (tgt->is_cop && !tgt->is_recent_attacker && snap.wanted_level >= 3 && snap.recent_cop_kills >= 2u) {
            const float scale = std::clamp(cfg.cop_mayhem_violent_scale, 0.50f, kMaxPenaltyScale);
            const float scaled = vanilla_delta * scale;
            out_verdict = ProfileVerdict::CommitPoliceKnownCopMayhem;
            out_delta   = std::isfinite(scaled) ? scaled : vanilla_delta;
            return;
        }

        if (tgt->is_human && !tgt->is_cop && !tgt->is_dead_or_dying && !tgt->is_cuffed && !tgt->is_fleeing &&
            snap.weapon_unarmed) {
            const float scale = std::clamp(cfg.witnessed_nonlethal_brawl_scale, kMinScale, 1.0f);
            const float scaled = vanilla_delta * scale;
            out_verdict = ProfileVerdict::CommitPoliceKnownBrawl;
            out_delta   = std::isfinite(scaled) ? scaled : vanilla_delta;
            return;
        }
    }

    const float scale = std::clamp(cfg.police_known_crime_scale, kMinScale, kMaxPenaltyScale);
    const float scaled = vanilla_delta * scale;
    out_verdict = ProfileVerdict::CommitPoliceKnownCrime;
    out_delta   = std::isfinite(scaled) ? scaled : vanilla_delta;
}

inline ProfileDecision evaluate_v2_event(float raw_delta,
                                         float vanilla_delta,
                                         uint32_t event_hash,
                                         uint32_t event_flags,
                                         TargetEntityKind target_kind,
                                         uint64_t target_lo,
                                         uint64_t target_hi,
                                         const WorldContextSnapshot& snap,
                                         const ProfileReworkConfig& cfg,
                                         const TargetContext* live_target = nullptr) noexcept
{
    ProfileDecision dec{};
    dec.out_delta = vanilla_delta;

    if (!cfg.enabled || !snap.world_ready ||
        !std::isfinite(raw_delta) || !std::isfinite(vanilla_delta) || vanilla_delta == 0.0f) {
        dec.verdict = ProfileVerdict::PassVanilla;
        return dec;
    }

    // Gate 0 — Mission / Cutscene Hygiene: preserve scripted story beats 100% vanilla by default.
    if (!cfg.rework_in_missions) {
        if (snap.in_mission) {
            dec.verdict = ProfileVerdict::SkippedMission;
            return dec;
        }
        if (snap.in_cutscene) {
            dec.verdict = ProfileVerdict::SkippedCutscene;
            return dec;
        }
    }

    // ---- Positive Vanilla Event (keep genuine positives; no silly unseen stealth/KO flips!) ----
    if (vanilla_delta > 0.0f) {
        const float scale = std::clamp(cfg.pro_gain_scale, kMinScale, kMaxProGainScale);
        const float scaled = vanilla_delta * scale;
        dec.verdict      = ProfileVerdict::PassPositivePro;
        dec.out_delta    = std::isfinite(scaled) ? scaled : vanilla_delta;
        dec.hud_sign     = (dec.out_delta > 0.0f) ? +1 : 0;
        dec.suppress_hud = (dec.out_delta <= 0.0f);
        return dec;
    }

    // ---- Negative Vanilla Event: strict realism priority pipeline ----
    const TargetContext* tgt = nullptr;
    if (live_target != nullptr) {
        tgt = live_target;
    } else if (target_kind == TargetEntityKind::Ped) {
        tgt = snap.find_target(target_lo, target_hi);
    } else if (target_kind == TargetEntityKind::None) {
        tgt = snap.find_recent_damaged_aggressor();
    }

    const float abs_raw      = std::fabs(raw_delta);
    const float abs_vanilla  = std::fabs(vanilla_delta);
    const bool  police_knows = does_police_know_now(snap);

    // Priority 1 — Absurd / Petty / Prop / Gravestone / Unseen Wild Animal Filter
    // ALWAYS 0.0, NEVER escrowed, ZERO HUD icon.
    if (cfg.suppress_prop_and_petty_events) {
        // 1a. Explicit INI hash blocklist
        if (cfg.is_petty_ignore_hash(event_hash)) {
            dec.verdict      = ProfileVerdict::SuppressPropOrPetty;
            dec.out_delta    = 0.0f;
            dec.hud_sign     = 0;
            dec.suppress_hud = true;
            return dec;
        }

        // 1b. Object / Prop target (gravestones, mailboxes, hydrants, trash cans, props)
        if (target_kind == TargetEntityKind::Object &&
            (snap.wanted_level == 0 || (event_flags & kEventFlagSevere) == 0u)) {
            dec.verdict      = ProfileVerdict::SuppressPropOrPetty;
            dec.out_delta    = 0.0f;
            dec.hud_sign     = 0;
            dec.suppress_hud = true;
            return dec;
        }

        // 1c. Non-ped minor mischief while clean (no severe flag, small delta, no police)
        if (target_kind != TargetEntityKind::Ped &&
            (event_flags & kEventFlagSevere) == 0u &&
            abs_raw <= cfg.petty_max_delta &&
            snap.wanted_level == 0 &&
            !snap.is_law_incident_active &&
            !snap.are_any_law_peds_aware) {
            dec.verdict      = ProfileVerdict::SuppressPropOrPetty;
            dec.out_delta    = 0.0f;
            dec.hud_sign     = 0;
            dec.suppress_hud = true;
            return dec;
        }

        // 1d. Unseen wild/non-human animal (or aggressive animal attacking player).
        // Witnessed cruelty to a non-aggressive domestic animal flows to WitnessPending escrow.
        if (tgt != nullptr && !tgt->is_human) {
            const bool aggressive_animal = tgt->is_in_combat || tgt->is_recent_attacker || tgt->is_hostile_rel;
            if ((!police_knows && !snap.witnesses_active) || aggressive_animal) {
                dec.verdict      = ProfileVerdict::SuppressUnseenAnimal;
                dec.out_delta    = 0.0f;
                dec.hud_sign     = 0;
                dec.suppress_hud = true;
                return dec;
            }
        }
    }

    // Priority 2 — Legitimate Self-Defense / Good Samaritan / Unintentional Vehicle Bump
    // ALWAYS 0.0 (or modest witnessed Good Samaritan +Pro), NEVER escrowed, ZERO false negative HUD.
    // Strictly gated to clean/unwanted player (wanted == 0, !ib_hard_offense, and clean_victim when
    // InnocentBystander is fresh) so fighting armed guards/clerks during a wanted rampage can NEVER
    // be excused as self-defense or awarded Good Samaritan +Pro.
    const bool player_clean_for_self_defense =
        (snap.wanted_level == 0) &&
        !snap.ib_hard_offense &&
        (!snap.ib_state_fresh || snap.ib_clean_victim);

    if (cfg.self_defense_suppress && player_clean_for_self_defense &&
        tgt != nullptr && tgt->is_human && !tgt->is_cop && !tgt->is_ib_provoked) {
        const bool ib_verified_aggressor =
            snap.ib_state_fresh && snap.ib_clean_victim && tgt->is_ib_aggressor;
        const bool damager_verified_attacker = tgt->is_recent_attacker;
        const bool active_shooter_threat     = tgt->is_active_threat;

        const bool helpless_surrendered =
            tgt->is_cuffed || (tgt->is_fleeing && !tgt->is_shooting && !tgt->is_in_combat && !ib_verified_aggressor);

        if ((ib_verified_aggressor || damager_verified_attacker || active_shooter_threat) && !helpless_surrendered) {
            // Optional witnessed / cop-present Good Samaritan +Pro bonus on neutralizing an armed threat
            const bool witnessed_or_cop =
                snap.are_any_law_peds_aware || snap.witnesses_active ||
                snap.nearby_cop_present || snap.nearby_civilian_witness;
            const bool neutralized_armed_threat =
                (active_shooter_threat || (ib_verified_aggressor && tgt->is_armed_lethal)) &&
                (tgt->is_dead_or_dying || tgt->is_incapacitated);

            if (cfg.enable_good_samaritan_pro &&
                snap.good_samaritan_pro_ready &&
                witnessed_or_cop &&
                neutralized_armed_threat &&
                cfg.good_samaritan_pro_delta > 0.0f) {
                dec.verdict      = ProfileVerdict::AwardGoodSamaritanPro;
                dec.out_delta    = std::clamp(cfg.good_samaritan_pro_delta, 0.5f, kMaxGoodSamaritanDelta);
                dec.hud_sign     = +1;
                dec.suppress_hud = false;
                dec.award_gs_pro = true;
                return dec;
            }

            dec.verdict      = ProfileVerdict::SuppressSelfDefense;
            dec.out_delta    = 0.0f;
            dec.hud_sign     = 0;
            dec.suppress_hud = true;
            return dec;
        }
    }

    // 2b. Unintentional low-speed vehicle bump (<14 m/s, non-fatal, non-cop, non-repeat, not flooring gas)
    if (cfg.suppress_minor_accidents &&
        snap.in_vehicle &&
        snap.is_driver &&
        snap.vehicle_collided_recently &&
        !snap.accelerating_hard &&
        !snap.player_shooting &&
        !snap.player_in_melee &&
        snap.wanted_level == 0 &&
        abs_vanilla <= 8.0f &&
        snap.vehicle_speed_mps >= 0.0f &&
        snap.vehicle_speed_mps < cfg.accidental_bump_max_mps &&
        snap.recent_accident_bumps < cfg.accident_max_repeats) {
        const bool target_killed = (tgt != nullptr && tgt->is_dead_or_dying);
        const bool target_cop    = (tgt != nullptr && tgt->is_cop);
        if (!target_killed && !target_cop) {
            dec.verdict      = ProfileVerdict::SuppressAccident;
            dec.out_delta    = 0.0f;
            dec.hud_sign     = 0;
            dec.suppress_hud = true;
            return dec;
        }
    }

    // Compute police-known severity-scaled delta (used immediately in Case A or stored in Escrow for B/C).
    ProfileVerdict commit_verdict = ProfileVerdict::CommitPoliceKnownCrime;
    float          scaled_delta   = vanilla_delta;
    compute_police_known_severity(vanilla_delta, tgt, snap, cfg, commit_verdict, scaled_delta);

    const bool masked   = cfg.honor_mask_identity && snap.player_face_concealed;
    const bool id_known = snap.law_identity_known;

    // Priority 3 — Police-Knowledge & Identity Gate
    if (!cfg.require_police_knowledge) {
        if (masked && !id_known) {
            dec.verdict      = ProfileVerdict::EscrowMaskedPending;
            dec.out_delta    = 0.0f;
            dec.escrow_delta = scaled_delta;
            dec.hud_sign     = 0;
            dec.suppress_hud = true;
            return dec;
        }
        dec.verdict      = commit_verdict;
        dec.out_delta    = scaled_delta;
        dec.hud_sign     = (scaled_delta < 0.0f) ? -1 : 0;
        dec.suppress_hud = (scaled_delta >= 0.0f);
        return dec;
    }

    // Case A — Police know NOW AND Identity known: commit immediately + native HUD icon.
    if (police_knows && (!masked || id_known)) {
        dec.verdict      = commit_verdict;
        dec.out_delta    = scaled_delta;
        dec.hud_sign     = (scaled_delta < 0.0f) ? -1 : 0;
        dec.suppress_hud = (scaled_delta >= 0.0f);
        return dec;
    }

    // Case B — Police know NOW BUT Player is Masked & Unidentified: 0.0 now, escrow MaskedPending.
    if (police_knows && masked && !id_known) {
        dec.verdict      = ProfileVerdict::EscrowMaskedPending;
        dec.out_delta    = 0.0f;
        dec.escrow_delta = scaled_delta;
        dec.hud_sign     = 0;
        dec.suppress_hud = true;
        return dec;
    }

    // Case C — Police do NOT know yet: 0.0 now (ZERO sky-karma, ZERO HUD), escrow WitnessPending.
    dec.verdict      = ProfileVerdict::EscrowWitnessPending;
    dec.out_delta    = 0.0f;
    dec.escrow_delta = scaled_delta;
    dec.hud_sign     = 0;
    dec.suppress_hud = true;
    return dec;
}

// ---- Bounded Pending-Report & Masked-ID Escrow Queue (pure C++20, max 16, zero alloc) --------

enum class EscrowState : uint8_t {
    Empty = 0,
    WitnessPending,
    MaskedPending,
};

struct EscrowEntry {
    EscrowState state                    = EscrowState::Empty;
    uint32_t    char_key                 = 0u; // Exact ResolveStoryChar key (*(active_char - 0x08))
    uint32_t    char_hash                = 0u; // [CStoryCharacter+0x04]
    uint32_t    event_hash               = 0u;
    uint32_t    event_flags              = 0u;
    float       raw_delta                = 0.0f;
    float       computed_scaled_delta    = 0.0f;
    bool        was_masked               = false;
    bool        saw_witness_active       = false;
    bool        baseline_incident_active = false;
    int32_t     baseline_wanted_score    = 0;
    uint64_t    created_ms               = 0u;
    uint64_t    witness_last_seen_ms     = 0u;
    uint64_t    escape_clean_since_ms    = 0u;
};

struct EscrowTickResult {
    uint32_t commit_count        = 0u;
    uint32_t dropped_witness     = 0u;
    uint32_t dropped_masked      = 0u;
    uint32_t promoted_to_masked  = 0u;
    uint32_t committed_witness   = 0u;
    uint32_t committed_masked    = 0u;
    std::array<EscrowEntry, kMaxEscrowEntries> to_commit{};
};

class EscrowQueue {
public:
    void clear() noexcept
    {
        for (auto& e : entries_) e = {};
        count_ = 0u;
    }

    bool empty() const noexcept { return count_ == 0u; }
    uint32_t size() const noexcept { return count_; }

    const std::array<EscrowEntry, kMaxEscrowEntries>& entries() const noexcept { return entries_; }

    // Push a new entry; if full (16 entries), evict the oldest slot so the queue stays strictly bounded.
    void push(const EscrowEntry& entry) noexcept
    {
        if (entry.state == EscrowState::Empty || entry.event_hash == 0u ||
            !std::isfinite(entry.computed_scaled_delta) || entry.computed_scaled_delta >= 0.0f) {
            return;
        }
        for (auto& slot : entries_) {
            if (slot.state == EscrowState::Empty) {
                slot = entry;
                ++count_;
                return;
            }
        }
        // Queue full: evict entry with smallest created_ms.
        size_t oldest_idx = 0u;
        for (size_t i = 1u; i < kMaxEscrowEntries; ++i) {
            if (entries_[i].created_ms < entries_[oldest_idx].created_ms) {
                oldest_idx = i;
            }
        }
        entries_[oldest_idx] = entry;
    }

    // Advance all pending entries against the current live 30 Hz world state.
    // Removes committed/expired entries before returning so caller can safely replay outside locks.
    EscrowTickResult tick(uint64_t now_ms,
                          uint32_t active_char_key,
                          const WorldContextSnapshot& snap,
                          const ProfileReworkConfig& cfg) noexcept
    {
        EscrowTickResult res{};
        if (count_ == 0u) return res;

        const bool masked        = cfg.honor_mask_identity && snap.player_face_concealed;
        const bool id_known      = snap.law_identity_known;
        const bool cop_has_sight = is_cop_actively_seeing_player(snap, kUnmaskSightRecentSec);
        const bool law_active    = (snap.wanted_level > 0) || snap.is_law_incident_active || snap.are_any_law_peds_aware;
        const bool completely_clear =
            (snap.wanted_level == 0) && !snap.is_law_incident_active &&
            !snap.witnesses_active && !snap.are_any_law_peds_aware;

        for (auto& e : entries_) {
            if (e.state == EscrowState::Empty) continue;

            // Protagonist mismatch safety: never commit an entry belonging to another protagonist.
            if (active_char_key != 0u && e.char_key != 0u && e.char_key != active_char_key) {
                e = {};
                --count_;
                continue;
            }

            if (e.state == EscrowState::WitnessPending) {
                const bool incident_started = (!e.baseline_incident_active && snap.is_law_incident_active);
                const bool score_increased  = (snap.wanted_score > e.baseline_wanted_score);
                const bool report_completed =
                    (snap.wanted_level > 0) || incident_started || snap.are_any_law_peds_aware || score_increased;

                if (report_completed) {
                    const bool identified_on_report =
                        !cfg.honor_mask_identity || !e.was_masked || id_known || (!masked && cop_has_sight);
                    if (identified_on_report) {
                        if (res.commit_count < kMaxEscrowEntries) {
                            res.to_commit[res.commit_count++] = e;
                        }
                        ++res.committed_witness;
                        e = {};
                        --count_;
                    } else {
                        // Crime was committed masked and player is still unidentified -> MaskedPending!
                        e.state                 = EscrowState::MaskedPending;
                        e.created_ms            = now_ms;
                        e.escape_clean_since_ms = 0u;
                        ++res.promoted_to_masked;
                    }
                    continue;
                }

                // Track witness activity & silencing grace window.
                const uint64_t age_ms = (now_ms >= e.created_ms) ? (now_ms - e.created_ms) : 0u;
                if (snap.witnesses_active) {
                    e.saw_witness_active   = true;
                    e.witness_last_seen_ms = now_ms;
                } else if (e.saw_witness_active) {
                    const uint64_t gone_ms = (now_ms >= e.witness_last_seen_ms) ? (now_ms - e.witness_last_seen_ms) : 0u;
                    if (gone_ms >= cfg.witness_clear_grace_ms) {
                        e = {};
                        --count_;
                        ++res.dropped_witness;
                        continue;
                    }
                } else if (age_ms >= cfg.witness_clear_grace_ms) {
                    // No witness ever appeared within witness_clear_grace_ms (3s engine latch window):
                    // drop unwitnessed solo act immediately so an unrelated cop encounter 10s later
                    // can never retroactively commit it.
                    e = {};
                    --count_;
                    ++res.dropped_witness;
                    continue;
                }

                // Overall 15s witness confirmation window timeout -> drop silently!
                if (age_ms >= cfg.witness_confirm_window_ms) {
                    e = {};
                    --count_;
                    ++res.dropped_witness;
                }
                continue;
            }

            if (e.state == EscrowState::MaskedPending) {
                // 1. Check unmasking in cop sight OR engine identity recognition while law active.
                if (law_active && (id_known || (!masked && cop_has_sight))) {
                    if (res.commit_count < kMaxEscrowEntries) {
                        res.to_commit[res.commit_count++] = e;
                    }
                    ++res.committed_masked;
                    e = {};
                    --count_;
                    continue;
                }

                // 2. Check clean getaway (wanted == 0, no incident, no witnesses, no cop aware for 3s).
                if (completely_clear) {
                    if (e.escape_clean_since_ms == 0u) {
                        e.escape_clean_since_ms = now_ms;
                    } else if (now_ms >= e.escape_clean_since_ms &&
                               (now_ms - e.escape_clean_since_ms) >= kMaskedEscapeGraceMs) {
                        e = {};
                        --count_;
                        ++res.dropped_masked;
                        continue;
                    }
                } else {
                    e.escape_clean_since_ms = 0u;
                }

                // 3. TTL expiry (180s default) -> drop silently.
                const uint64_t age_ms = (now_ms >= e.created_ms) ? (now_ms - e.created_ms) : 0u;
                if (age_ms >= cfg.masked_pending_ttl_ms) {
                    e = {};
                    --count_;
                    ++res.dropped_masked;
                }
            }
        }
        return res;
    }

private:
    std::array<EscrowEntry, kMaxEscrowEntries> entries_{};
    uint32_t count_ = 0u;
};

// Pure passive Clean-Record cooling calculation (simulates heat fading over clean freeroam time).
// NEVER recovers if Irredeemable (condition == 3), NEVER recovers past Hardened/Neutral ceiling,
// NEVER ticks while wanted, under law incident, witnessed, with pending escrow, or within cooldown.
inline float compute_clean_record_recovery_step(float current_val,
                                                int32_t current_level,
                                                uint32_t current_condition,
                                                float hardened_ceiling,
                                                float dt_sec,
                                                uint64_t now_ms,
                                                uint64_t last_police_crime_ms,
                                                bool is_clean_and_escrow_empty,
                                                const ProfileReworkConfig& cfg) noexcept
{
    if (!cfg.enabled || !is_clean_and_escrow_empty) return 0.0f;
    if (cfg.clean_record_recovery_per_min <= 0.0f || dt_sec <= 0.0f || !std::isfinite(dt_sec)) return 0.0f;
    if (!std::isfinite(current_val) || !std::isfinite(hardened_ceiling)) return 0.0f;
    if (hardened_ceiling >= 0.0f) return 0.0f;              // Binary-verified: >= 0.0f is always Level 7 (Professional)
    if (current_condition == kTempConditionIrredeem) return 0.0f;
    if (current_level > kTempLevelHardened) return 0.0f;    // Never passively promote past Hardened (Level 5 -> max_val -11)
    if (current_val >= hardened_ceiling) return 0.0f;

    const uint64_t cooldown_ms = static_cast<uint64_t>(cfg.clean_record_cooldown_sec) * 1000ull;
    if (last_police_crime_ms != 0u) {
        if (now_ms < last_police_crime_ms || (now_ms - last_police_crime_ms) < cooldown_ms) {
            return 0.0f;
        }
    }

    const float step = (cfg.clean_record_recovery_per_min / 60.0f) * dt_sec;
    if (!std::isfinite(step) || step <= 0.0f) return 0.0f;
    const float room = hardened_ceiling - current_val;
    return (step < room) ? step : room;
}

inline const char* verdict_name(ProfileVerdict v) noexcept
{
    switch (v) {
        case ProfileVerdict::PassVanilla:                 return "pass_vanilla";
        case ProfileVerdict::SkippedMission:              return "skipped_mission";
        case ProfileVerdict::SkippedCutscene:             return "skipped_cutscene";
        case ProfileVerdict::SuppressPropOrPetty:         return "suppress_prop_petty";
        case ProfileVerdict::SuppressUnseenAnimal:        return "suppress_unseen_animal";
        case ProfileVerdict::SuppressSelfDefense:         return "suppress_self_defense";
        case ProfileVerdict::SuppressAccident:            return "suppress_accident";
        case ProfileVerdict::AwardGoodSamaritanPro:       return "good_samaritan_pro";
        case ProfileVerdict::EscrowWitnessPending:        return "escrow_witness_pending";
        case ProfileVerdict::EscrowMaskedPending:         return "escrow_masked_pending";
        case ProfileVerdict::CommitPoliceKnownCrime:      return "police_known_crime";
        case ProfileVerdict::CommitPoliceKnownBrawl:      return "police_known_brawl";
        case ProfileVerdict::CommitPoliceKnownVulnerable: return "police_known_vulnerable";
        case ProfileVerdict::CommitPoliceKnownCopMayhem:  return "police_known_cop_mayhem";
        case ProfileVerdict::PassPositivePro:             return "pass_positive_pro";
    }
    return "unknown";
}

} // namespace criminal_profile_rework
