#pragma once

// SleepRestPolicy.hpp — Pure C++20 data definitions, JSON payload parsing, buff-pacing
// policy, and bounded formatting helpers for SleepRestBridge.asi (unit-testable offline).

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

namespace sleep_rest_bridge {

// Verified GTA VI 1.0.2.1 protagonist character hashes & Story Vitals Script VM metadata.
constexpr uint32_t kCharHashLucia = 0xD058819Fu;
constexpr uint32_t kCharHashJason = 0x072B3FF4u;

constexpr size_t   kTypeEntryStride = 0x88u;
constexpr uint32_t kVtIdxLucia      = 0x0B9Du; // 0x0B9D * 0x88 = 0x62B68
constexpr uint32_t kVtIdxJason      = 0x1175u; // 0x1175 * 0x88 = 0x94628

constexpr uint64_t kVtSigLucia      = 0x7A68885AE5FD191Aull;
constexpr uint64_t kVtSigJason      = 0xB7B283EC17D6708Bull;

constexpr uint32_t kActiveSleepPcLucia = 0x1F7330u;
constexpr uint32_t kActiveSleepPcJason = 0x222513u;

constexpr uint32_t kOtherSyncPcLucia   = 0x0BCA8Du;
constexpr uint32_t kOtherSyncPcJason   = 0x126BA7u;

constexpr uint64_t kBytecodeSigActiveSleep = 0x37EB25CD1F1CAB37ull;
constexpr uint64_t kBytecodeSigOtherSync   = 0x06C6ED8B0301AB37ull;
constexpr uint64_t kBytecodeSigApplyBuff   = 0x5D3EB6A75CAA96D6ull;

constexpr uint32_t kWellRestedBuffHash     = 0x42DDA765u;
constexpr uint32_t kApplyBuffPc            = 0x7EF2F7u;

constexpr uint64_t kBuffMsgWaitMs              = 3000ull;
constexpr uint64_t kBuffMaxAgeMs               = 4000ull;
constexpr uint64_t kRestReqMaxAgeMs            = 5000ull;
constexpr uint64_t kPostRestVerifyDelayMs      = 1500ull;
constexpr uint64_t kPostRestVerifyMaxAgeMs     = 8000ull;
constexpr uint64_t kPauseRowRemoveHysteresisMs = 2500ull;

struct LeadVitalsSpec {
    uint32_t    char_hash;
    uint32_t    vt_index;
    uint64_t    vt_sig;
    uint32_t    active_sleep_pc;
    uint32_t    other_sync_pc;
    const char* name;

    [[nodiscard]] constexpr size_t vt_offset() const noexcept
    {
        return static_cast<size_t>(vt_index) * kTypeEntryStride;
    }
};

constexpr std::array<LeadVitalsSpec, 2> kLeadSpecs = {{
    { kCharHashLucia, kVtIdxLucia, kVtSigLucia, kActiveSleepPcLucia, kOtherSyncPcLucia, "Lucia" },
    { kCharHashJason, kVtIdxJason, kVtSigJason, kActiveSleepPcJason, kOtherSyncPcJason, "Jason" },
}};

static_assert(kLeadSpecs[0].vt_offset() == 0x62B68u, "Lucia vitals vtable offset mismatch");
static_assert(kLeadSpecs[1].vt_offset() == 0x94628u, "Jason vitals vtable offset mismatch");

[[nodiscard]] inline constexpr const LeadVitalsSpec* find_lead_by_vtable(
    uint64_t rec_vt,
    uint64_t vitals_types_base) noexcept
{
    if (vitals_types_base == 0u || rec_vt < vitals_types_base) return nullptr;
    const uint64_t rel = rec_vt - vitals_types_base;
    for (const auto& spec : kLeadSpecs) {
        if (rel == spec.vt_offset()) {
            return &spec;
        }
    }
    return nullptr;
}

[[nodiscard]] inline constexpr const LeadVitalsSpec* find_other_lead(uint32_t active_char_hash) noexcept
{
    if (active_char_hash == kCharHashLucia) return &kLeadSpecs[1];
    if (active_char_hash == kCharHashJason) return &kLeadSpecs[0];
    return nullptr;
}

[[nodiscard]] inline constexpr const char* lead_name_or_unknown(uint32_t char_hash) noexcept
{
    if (char_hash == kCharHashLucia) return "Lucia";
    if (char_hash == kCharHashJason) return "Jason";
    return "Unknown";
}

struct RestRequestPayload {
    bool        sync_partner = true;
    bool        partner_only = false;
    char        source[48]   = "motel_sleep";
};

struct PauseEntryRequestPayload {
    bool active    = false;
    char label[64] = "";
    char mode[24]  = "car";
};

inline bool extract_json_bool(std::string_view json, std::string_view key, bool fallback) noexcept
{
    if (json.empty() || key.empty()) return fallback;
    char needle[64] = {};
    if (key.size() + 3u > sizeof(needle)) return fallback;
    needle[0] = '"';
    std::memcpy(needle + 1u, key.data(), key.size());
    needle[key.size() + 1u] = '"';
    const std::string_view qkey(needle, key.size() + 2u);

    size_t pos = json.find(qkey);
    while (pos != std::string_view::npos) {
        size_t i = pos + qkey.size();
        while (i < json.size() && std::isspace(static_cast<unsigned char>(json[i]))) ++i;
        if (i < json.size() && json[i] == ':') {
            ++i;
            while (i < json.size() && std::isspace(static_cast<unsigned char>(json[i]))) ++i;
            if (i + 4u <= json.size() && json.substr(i, 4u) == "true") return true;
            if (i + 5u <= json.size() && json.substr(i, 5u) == "false") return false;
            if (i < json.size() && json[i] == '1') return true;
            if (i < json.size() && json[i] == '0') return false;
            return fallback;
        }
        pos = json.find(qkey, pos + 1u);
    }
    return fallback;
}

inline void extract_json_string(
    std::string_view json,
    std::string_view key,
    char* out_buf,
    size_t out_cap,
    std::string_view fallback) noexcept
{
    if (!out_buf || out_cap == 0u) return;
    auto copy_fallback = [&]() noexcept {
        const size_t n = std::min(fallback.size(), out_cap - 1u);
        if (n > 0u) std::memcpy(out_buf, fallback.data(), n);
        out_buf[n] = '\0';
    };

    if (json.empty() || key.empty() || key.size() + 3u > 64u) {
        copy_fallback();
        return;
    }
    char needle[64] = {};
    needle[0] = '"';
    std::memcpy(needle + 1u, key.data(), key.size());
    needle[key.size() + 1u] = '"';
    const std::string_view qkey(needle, key.size() + 2u);

    size_t pos = json.find(qkey);
    while (pos != std::string_view::npos) {
        size_t i = pos + qkey.size();
        while (i < json.size() && std::isspace(static_cast<unsigned char>(json[i]))) ++i;
        if (i < json.size() && json[i] == ':') {
            ++i;
            while (i < json.size() && std::isspace(static_cast<unsigned char>(json[i]))) ++i;
            if (i < json.size() && json[i] == '"') {
                ++i;
                size_t w = 0u;
                while (i < json.size() && json[i] != '"' && w + 1u < out_cap) {
                    const unsigned char c = static_cast<unsigned char>(json[i]);
                    if (c == '\\' && i + 1u < json.size()) {
                        ++i;
                        const unsigned char esc = static_cast<unsigned char>(json[i]);
                        if (esc >= 0x20u && esc <= 0x7Eu && esc != '"' && esc != '\\') {
                            out_buf[w++] = static_cast<char>(esc);
                        }
                        ++i;
                        continue;
                    }
                    if (c >= 0x20u && c <= 0x7Eu && c != '"' && c != '\\') {
                        out_buf[w++] = static_cast<char>(c);
                    }
                    ++i;
                }
                out_buf[w] = '\0';
                if (w == 0u) copy_fallback();
                return;
            }
            copy_fallback();
            return;
        }
        pos = json.find(qkey, pos + 1u);
    }
    copy_fallback();
}

inline RestRequestPayload parse_rest_request(std::string_view payload_json) noexcept
{
    RestRequestPayload req{};
    req.sync_partner = extract_json_bool(payload_json, "sync_partner", true);
    req.partner_only = extract_json_bool(payload_json, "partner_only", false);
    extract_json_string(payload_json, "source", req.source, sizeof(req.source), "motel_sleep");
    return req;
}

inline PauseEntryRequestPayload parse_pause_entry_request(std::string_view payload_json) noexcept
{
    PauseEntryRequestPayload req{};
    req.active = extract_json_bool(payload_json, "active", false);
    extract_json_string(payload_json, "label", req.label, sizeof(req.label), "");
    extract_json_string(payload_json, "mode", req.mode, sizeof(req.mode), "car");
    if (req.label[0] == '\0') {
        req.active = false;
    }
    return req;
}

enum class BuffDecision : uint8_t {
    ApplyNow = 0,
    WaitForMessageSlot = 1,
    AbortStaleOrSwitched = 2,
};

[[nodiscard]] inline constexpr BuffDecision decide_buff_timing(
    uint32_t expected_char_hash,
    uint32_t current_char_hash,
    uint64_t age_ms,
    int32_t  msg_allowed /* -1=unknown, 0=blocked, 1=allowed */) noexcept
{
    if (age_ms > kBuffMaxAgeMs) {
        return BuffDecision::AbortStaleOrSwitched;
    }
    if (expected_char_hash != 0u && current_char_hash != expected_char_hash) {
        return BuffDecision::AbortStaleOrSwitched;
    }
    if (msg_allowed == 0 && age_ms < kBuffMsgWaitMs) {
        return BuffDecision::WaitForMessageSlot;
    }
    return BuffDecision::ApplyNow;
}

// Guard against false partner-only sync (e.g. gym locker room stamina rise falsely firing
// vanilla_sleep while the active lead is still tired in upstream Story Vitals).
[[nodiscard]] inline constexpr bool should_allow_partner_only_sync(
    bool     active_tired_before,
    uint32_t active_slept_before) noexcept
{
    return !active_tired_before && active_slept_before != 0u;
}

// Matches Motels.dll (0x180017AF2..0x180017B93): partner sync commits (+0x78 = target_slept_ts,
// +0x69 = 0) whenever the VM call completes without SEH fault (call_ok == true), regardless of
// whether the VM method's low return byte (`saved`) is 0 or 1.
[[nodiscard]] inline constexpr bool should_commit_partner_sync(bool call_ok) noexcept
{
    return call_ok;
}

[[nodiscard]] inline constexpr bool partner_sync_saved_flag(
    bool     call_ok,
    uint64_t raw_ret) noexcept
{
    return call_ok && ((raw_ret & 0xFFu) != 0u);
}

// Verified partner sync success: VM call succeeded without SEH fault AND read-back +0x78 matches
// target_slept_ts (independent of whether VM return byte `saved` was 0 or 1).
[[nodiscard]] inline constexpr bool is_partner_sync_success(
    bool     call_ok,
    uint32_t other_slept_after,
    uint32_t target_slept_ts) noexcept
{
    return call_ok && target_slept_ts != 0u && other_slept_after == target_slept_ts;
}

// Advances an unpaused elapsed timer (clamped per tick) while freezing accumulation whenever
// the game is paused so Pause Menu dwell time never expires camper/car hysteresis timers.
inline uint64_t advance_unpaused_timer_ms(
    uint64_t  accum_ms,
    uint64_t& last_wall_ms,
    uint64_t  now_wall_ms,
    bool      paused,
    uint64_t  max_step_ms = 250ull) noexcept
{
    if (last_wall_ms == 0u) {
        last_wall_ms = now_wall_ms;
        return accum_ms;
    }
    const uint64_t dt = (now_wall_ms >= last_wall_ms) ? (now_wall_ms - last_wall_ms) : 0u;
    last_wall_ms = now_wall_ms;
    if (paused || dt == 0u) return accum_ms;
    return accum_ms + ((dt > max_step_ms) ? max_step_ms : dt);
}

// Load-order tolerance on scrVm::DispatchMethod (0x03DE1F10), matching Motels.dll (0x180013EB1):
// accepts EITHER the exact 20-byte vanilla prologue OR an existing 0xE9 / 0xFF 0x25 detour
// installed by an earlier-loaded plugin (e.g. Motels.asi / rvcamp.asi) or hot-reload.
[[nodiscard]] inline bool is_supported_dispatch_prologue(
    const uint8_t* actual,
    size_t         actual_len,
    const uint8_t* expected,
    size_t         expected_len,
    bool&          out_is_detoured) noexcept
{
    out_is_detoured = false;
    if (!actual || !expected || expected_len == 0u || actual_len < expected_len) {
        return false;
    }
    if (std::memcmp(actual, expected, expected_len) == 0) {
        return true;
    }
    if (actual_len >= 2u && (actual[0] == 0xE9u || (actual[0] == 0xFFu && actual[1] == 0x25u))) {
        out_is_detoured = true;
        return true;
    }
    return false;
}

// Hysteresis before removing the native Pause Menu "Nap in Car" / "Sleep in Camper" row so
// brief movement/input jitter never churns Pause Menu registration (and never yanks while paused).
[[nodiscard]] inline constexpr bool should_unregister_pause_row(
    bool     desired_active,
    bool     is_registered,
    bool     pause_menu_open,
    uint64_t inactive_elapsed_ms) noexcept
{
    if (!is_registered || desired_active) return false;
    if (pause_menu_open) return false;
    return inactive_elapsed_ms >= kPauseRowRemoveHysteresisMs;
}

// Guard against overwriting the other protagonist's upstream Vitals last_slept backwards
// when they are already rested with an equal-or-newer timestamp (e.g. after Motels.asi /
// rvcamp.asi / background Story Vitals already updated them).
[[nodiscard]] inline constexpr bool should_sync_other_lead(
    bool     other_tired_before,
    uint32_t other_slept_before,
    uint32_t target_slept_ts) noexcept
{
    if (target_slept_ts == 0u) return false;
    if (other_tired_before) return true;
    return other_slept_before < target_slept_ts;
}

struct VitalsStatusSnapshot {
    bool     valid             = false;
    uint32_t active_char       = 0u;
    bool     active_tired      = false;
    bool     active_hungry     = false;
    uint32_t active_last_slept = 0u;
    uint32_t active_last_ate   = 0u;
    bool     other_found       = false;
    uint32_t other_char        = 0u;
    bool     other_tired       = false;
    uint32_t other_last_slept  = 0u;
};

struct RestResultSummary {
    bool     ok                  = false;
    bool     partner_only        = false;
    uint32_t active_char         = 0u;
    bool     active_tired_before = false;
    bool     active_tired_after  = false;
    uint32_t active_slept_before = 0u;
    uint32_t active_slept_after  = 0u;
    bool     partner_synced      = false;
    uint32_t other_char          = 0u;
    bool     other_tired_before  = false;
    bool     other_tired_after   = false;
    uint32_t other_slept_before  = 0u;
    uint32_t other_slept_after   = 0u;
    char     source[48]          = "motel_sleep";
};

inline size_t format_status_json(const VitalsStatusSnapshot& s, char* buf, size_t cap) noexcept
{
    if (!buf || cap == 0u) return 0u;
    const int n = std::snprintf(
        buf, cap,
        "{\"valid\":%s,\"active_char\":%u,\"active_name\":\"%s\",\"active_tired\":%s,"
        "\"active_hungry\":%s,\"active_last_slept\":%u,\"active_last_ate\":%u,"
        "\"other_found\":%s,\"other_char\":%u,\"other_name\":\"%s\","
        "\"other_tired\":%s,\"other_last_slept\":%u}",
        s.valid ? "true" : "false",
        s.active_char,
        lead_name_or_unknown(s.active_char),
        s.active_tired ? "true" : "false",
        s.active_hungry ? "true" : "false",
        s.active_last_slept,
        s.active_last_ate,
        s.other_found ? "true" : "false",
        s.other_char,
        lead_name_or_unknown(s.other_char),
        s.other_tired ? "true" : "false",
        s.other_last_slept);
    if (n <= 0) {
        buf[0] = '\0';
        return 0u;
    }
    return std::min(static_cast<size_t>(n), cap - 1u);
}

inline size_t format_result_json(const RestResultSummary& r, char* buf, size_t cap) noexcept
{
    if (!buf || cap == 0u) return 0u;
    const int n = std::snprintf(
        buf, cap,
        "{\"ok\":%s,\"partner_only\":%s,\"source\":\"%s\","
        "\"active_char\":%u,\"active_name\":\"%s\","
        "\"active_tired_before\":%s,\"active_tired_after\":%s,"
        "\"active_slept_before\":%u,\"active_slept_after\":%u,"
        "\"partner_synced\":%s,\"other_char\":%u,\"other_name\":\"%s\","
        "\"other_tired_before\":%s,\"other_tired_after\":%s,"
        "\"other_slept_before\":%u,\"other_slept_after\":%u}",
        r.ok ? "true" : "false",
        r.partner_only ? "true" : "false",
        r.source,
        r.active_char,
        lead_name_or_unknown(r.active_char),
        r.active_tired_before ? "true" : "false",
        r.active_tired_after ? "true" : "false",
        r.active_slept_before,
        r.active_slept_after,
        r.partner_synced ? "true" : "false",
        r.other_char,
        lead_name_or_unknown(r.other_char),
        r.other_tired_before ? "true" : "false",
        r.other_tired_after ? "true" : "false",
        r.other_slept_before,
        r.other_slept_after);
    if (n <= 0) {
        buf[0] = '\0';
        return 0u;
    }
    return std::min(static_cast<size_t>(n), cap - 1u);
}

} // namespace sleep_rest_bridge
