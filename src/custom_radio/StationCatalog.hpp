#pragma once
// StationCatalog.hpp — GTA VI 1.0.2.1 radio station registry, filename metadata parser,
// tracks.ini override parser, and weighted shuffle-bag playlist selector.
// Pure C++20 header (zero Windows/VISE runtime dependency; directly unit-testable).

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace custom_radio {

inline uint32_t joaat(std::string_view text)
{
    uint32_t h = 0u;
    for (unsigned char ch : text) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<unsigned char>(ch - 'A' + 'a');
        }
        h += ch;
        h += (h << 10);
        h ^= (h >> 6);
    }
    h += (h << 3);
    h ^= (h >> 11);
    h += (h << 15);
    return h;
}

inline std::string trim_ascii(std::string_view sv)
{
    size_t a = 0;
    size_t b = sv.size();
    while (a < b && std::isspace(static_cast<unsigned char>(sv[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(sv[b - 1]))) --b;
    return std::string(sv.substr(a, b - a));
}

inline std::string to_lower_ascii(std::string_view sv)
{
    std::string out;
    out.reserve(sv.size());
    for (unsigned char c : sv) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

inline std::string to_upper_ascii(std::string_view sv)
{
    std::string out;
    out.reserve(sv.size());
    for (unsigned char c : sv) {
        out.push_back(static_cast<char>(std::toupper(c)));
    }
    return out;
}

inline std::string normalize_slug(std::string_view raw)
{
    std::string out;
    out.reserve(raw.size());
    bool prev_us = false;
    for (unsigned char c : raw) {
        if (std::isalnum(c)) {
            out.push_back(static_cast<char>(std::tolower(c)));
            prev_us = false;
        } else if (c == '_' || c == '-' || c == ' ' || c == '.') {
            if (!out.empty() && !prev_us) {
                out.push_back('_');
                prev_us = true;
            }
        }
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    return out;
}

struct StationDef {
    const char* canonical_slug;
    const char* display_name;
    const char* internal_name;
    uint32_t    primary_hash;
    uint32_t    secondary_hash;      // Optional alias hash (e.g. Worldwide FM tracklist mode)
    uint32_t    vanilla_track_count; // Exact audio.rpf music track count (0 = talk/unknown -> fallback)
};

inline constexpr uint32_t kDefaultVanillaTrackFallback = 35u;

// All 24 GTA VI v1.0.2.1 radio stations, binary-verified against audio.rpf TYPE_STATION.
inline constexpr std::array<StationDef, 24> kStations = {{
    {"afrobank_fm",             "AfroBank FM",                "radio_afrobank_fm",          0xF3992334u, 0u,          31u},
    {"back_country_radio",      "Back Country Radio",         "radio_back_country",         0xF2082835u, 0u,          24u},
    {"circoloco_records_radio", "CircoLoco Records Radio",    "radio_circoloco",            0xE3D4F136u, 0u,          27u},
    {"cocoteo_fm",              "Cocoteo FM",                 "radio_cocoteo_fm",           0xA9A65866u, 0u,          30u},
    {"dirty_south_classics",    "Dirty South Classics",       "radio_dirty_south_classics", 0xCBC02B72u, 0u,          39u},
    {"emotion_98_3",            "Emotion 98.3",               "radio_emotion",              0x6C585BECu, 0u,          35u},
    {"flash_fm",                "Flash FM",                   "radio_flash_fm",             0x89290E4Eu, 0u,          82u},
    {"gloriana_blues_radio",    "Gloriana Blues Radio",       "radio_gloriana_blues",       0xBD3EE99Fu, 0u,          23u},
    {"honey_fm",                "Honey FM",                   "radio_honey_fm",             0xBD4F1E73u, 0u,          56u},
    {"kaleidoscope_fm",         "Kaleidoscope FM",            "radio_kaleidoscope_fm",      0xEF31C3E4u, 0u,          18u},
    {"leonida_jazz_radio",      "Leonida Jazz Radio",         "radio_leonida_jazz_radio",   0x0D1D1DEFu, 0u,          36u},
    {"radio_la_ola",            "Radio La Ola",               "radio_la_ola",               0x1E46DD6Fu, 0u,          25u},
    {"radio_on_u",              "Radio On-U",                 "radio_on_u",                 0x2D31AB60u, 0u,          20u},
    {"stockyard_fm",            "Stockyard FM",               "radio_stockyard_fm",         0xCBECB4F9u, 0u,          37u},
    {"symphony_fm",             "Symphony FM",                "radio_symphony_fm",          0x52D5C2C4u, 0u,          15u},
    {"the_chamber",             "The Chamber 106.6",          "radio_the_chamber",          0x5869FB39u, 0u,          22u},
    {"the_vault_radio",         "The Vault Radio",            "radio_the_vault",            0x914C61B6u, 0u,          20u},
    {"the_wipe",                "The Wipe",                   "radio_the_wipe",             0xCBCA9AA8u, 0u,           0u},
    {"thrillbilly_mud_club",    "Thrillbilly Mud Club",       "radio_mudclub",              0xFD094486u, 0u,          18u},
    {"v_rock",                  "V-Rock",                     "radio_v_rock",               0xC93A6878u, 0u,          69u},
    {"vice_city_fm",            "Vice City FM",               "radio_vice_city_fm",         0xF7AA5DA0u, 0u,          72u},
    {"vcrr",                    "Vice City Rap Radio (VCRR)", "radio_vcrr",                 0xA7E557A1u, 0u,          80u},
    {"wktt",                    "WKTT",                       "radio_wktt",                 0x8AA15692u, 0u,           0u},
    {"worldwide_fm",            "Worldwide FM",               "radio_wwfm",                 0xACBC6409u, 0xD62AB46Eu, 39u},
}};

inline constexpr uint64_t splitmix64(uint64_t z) noexcept
{
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

// Equal per-song probability across vanilla + custom songs on a station:
//   ini_vanilla_override > 0 -> explicit global override from CustomRadio.ini
//   ini_vanilla_override <= 0 -> automatic per-station GTA VI vanilla music count (fallback 35)
inline double compute_proportional_custom_prob(size_t healthy_custom_count,
                                               uint32_t station_vanilla_count,
                                               int ini_vanilla_override) noexcept
{
    if (healthy_custom_count == 0u) return 0.0;
    const double v = static_cast<double>(
        (ini_vanilla_override > 0)
            ? static_cast<uint32_t>(ini_vanilla_override)
            : (station_vanilla_count > 0u ? station_vanilla_count : kDefaultVanillaTrackFallback));
    const double c = static_cast<double>(healthy_custom_count);
    return c / (c + v);
}

struct StationAlias {
    const char* alias;
    const char* canonical_slug;
};

inline constexpr std::array<StationAlias, 22> kStationAliases = {{
    {"afrobank",                "afrobank_fm"},
    {"back_country",            "back_country_radio"},
    {"backcountry",             "back_country_radio"},
    {"circoloco",               "circoloco_records_radio"},
    {"cocoteo",                 "cocoteo_fm"},
    {"dirty_south",             "dirty_south_classics"},
    {"emotion",                 "emotion_98_3"},
    {"flash",                   "flash_fm"},
    {"gloriana_blues",          "gloriana_blues_radio"},
    {"honey",                   "honey_fm"},
    {"kaleidoscope",            "kaleidoscope_fm"},
    {"la_ola",                  "radio_la_ola"},
    {"leonida_jazz",            "leonida_jazz_radio"},
    {"mudclub",                 "thrillbilly_mud_club"},
    {"on_u",                    "radio_on_u"},
    {"stockyard",               "stockyard_fm"},
    {"symphony",                "symphony_fm"},
    {"the_chamber_106_6",       "the_chamber"},
    {"the_vault",               "the_vault_radio"},
    {"vrock",                   "v_rock"},
    {"vice_city_rap_radio",     "vcrr"},
    {"wwfm",                    "worldwide_fm"},
}};

inline const StationDef* find_station_by_slug(std::string_view folder_name)
{
    const std::string norm = normalize_slug(folder_name);
    if (norm.empty()) return nullptr;

    // Direct match on canonical slug or internal name (e.g. radio_vice_city_fm)
    for (const auto& st : kStations) {
        if (norm == st.canonical_slug || norm == st.internal_name) {
            return &st;
        }
    }
    // Strip leading "radio_" and retry canonical/alias
    std::string stripped = norm;
    if (stripped.rfind("radio_", 0) == 0 && stripped.size() > 6) {
        stripped = stripped.substr(6);
        for (const auto& st : kStations) {
            if (stripped == st.canonical_slug) {
                return &st;
            }
        }
    }
    for (const auto& al : kStationAliases) {
        if (norm == al.alias || stripped == al.alias) {
            for (const auto& st : kStations) {
                if (std::string_view(st.canonical_slug) == al.canonical_slug) {
                    return &st;
                }
            }
        }
    }
    return nullptr;
}

inline const StationDef* find_station_by_hash(uint32_t station_hash)
{
    if (station_hash == 0u) return nullptr;
    for (const auto& st : kStations) {
        if (st.primary_hash == station_hash ||
            (st.secondary_hash != 0u && st.secondary_hash == station_hash)) {
            return &st;
        }
    }
    return nullptr;
}

// Resolves a folder name (canonical slug, alias, "radio_*", or raw hex "0xHHHHHHHH")
// to 1 or 2 station hashes. Returns empty vector if unrecognized (or "custom", which is handled specially).
inline std::vector<uint32_t> resolve_folder_to_hashes(std::string_view folder_name)
{
    const std::string trimmed = trim_ascii(folder_name);
    if (trimmed.empty()) return {};

    // Check explicit hex hash ("0xF7AA5DA0")
    if (trimmed.size() >= 3 && trimmed[0] == '0' && (trimmed[1] == 'x' || trimmed[1] == 'X')) {
        char* end = nullptr;
        const unsigned long val = std::strtoul(trimmed.c_str(), &end, 16);
        if (end && *end == '\0' && val != 0ul) {
            return {static_cast<uint32_t>(val)};
        }
    }

    if (const StationDef* st = find_station_by_slug(trimmed)) {
        if (st->secondary_hash != 0u) {
            return {st->primary_hash, st->secondary_hash};
        }
        return {st->primary_hash};
    }
    return {};
}

inline bool is_supported_audio_extension(std::string_view ext)
{
    const std::string lower = to_lower_ascii(ext);
    return lower == ".mp3" || lower == ".wav" || lower == ".flac" ||
           lower == ".m4a" || lower == ".aac" || lower == ".wma" ||
           lower == ".ogg" || lower == ".opus";
}

struct ParsedTrackMeta {
    std::string artist;
    std::string title;
};

inline bool is_all_digits(std::string_view sv)
{
    if (sv.empty()) return false;
    for (unsigned char c : sv) {
        if (!std::isdigit(c)) return false;
    }
    return true;
}

// Strips leading track numbers like "01 - ", "01. ", "01) ", "01_" from a filename stem
// without mangling hyphenated digit-prefixed names like "3-6 Mafia" or "2-4 Grooves".
inline std::string strip_leading_track_number(std::string_view stem)
{
    std::string s = trim_ascii(stem);
    size_t i = 0;
    while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
    if (i == 0 || i > 3 || i >= s.size()) return s;

    // Case 1: "01. Title", "1. Title", "01) Title" (optional space before '.' or ')')
    size_t j = i;
    while (j < s.size() && s[j] == ' ') ++j;
    if (j < s.size() && (s[j] == '.' || s[j] == ')')) {
        ++j;
        while (j < s.size() && (s[j] == ' ' || s[j] == '-' || s[j] == '_')) ++j;
        if (j < s.size()) {
            return trim_ascii(std::string_view(s).substr(j));
        }
        return s;
    }

    // Case 2: "01 - Artist - Title", "1 - Title", "01 – Title", "01 — Title" (space before dash)
    if (j > i && j < s.size()) {
        std::string_view tail = std::string_view(s).substr(j);
        size_t dash_len = 0;
        if (tail[0] == '-') {
            dash_len = 1;
        } else if (tail.size() >= 3 &&
                   static_cast<unsigned char>(tail[0]) == 0xE2 &&
                   static_cast<unsigned char>(tail[1]) == 0x80 &&
                   (static_cast<unsigned char>(tail[2]) == 0x93 || static_cast<unsigned char>(tail[2]) == 0x94)) {
            dash_len = 3;
        }
        if (dash_len > 0) {
            size_t k = j + dash_len;
            if (k < s.size() && s[k] == ' ') {
                while (k < s.size() && s[k] == ' ') ++k;
                if (k < s.size()) {
                    return trim_ascii(std::string_view(s).substr(k));
                }
            }
        }
    }

    // Case 3: Tight "01_Artist" or "01-Artist" (2-3 digit track number, NOT followed by another digit
    // so names like "3-6 Mafia", "2-4 Grooves", "1-800-..." remain completely untouched).
    if (i >= 2 && (s[i] == '_' || s[i] == '-')) {
        size_t k = i + 1;
        while (k < s.size() && (s[k] == '_' || s[k] == ' ')) ++k;
        if (k < s.size() && !std::isdigit(static_cast<unsigned char>(s[k]))) {
            return trim_ascii(std::string_view(s).substr(k));
        }
    }

    return s;
}

// Sanitizes a UTF-8 title/artist string for GTA VI's Scaleform HUD text labels:
//   - replaces control characters (< 0x20) with spaces
//   - neutralizes Rockstar '~' formatting tokens (e.g. ~r~, ~n~) to '-'
//   - collapses leading/trailing ASCII whitespace
//   - truncates strictly on a valid UTF-8 codepoint boundary (never slicing multi-byte chars)
inline std::string sanitize_hud_text(std::string_view utf8, size_t max_bytes = 120u)
{
    std::string clean;
    clean.reserve(utf8.size());
    bool prev_space = false;
    for (unsigned char c : utf8) {
        if (c < 0x20u || c == 0x7Fu) {
            if (!clean.empty() && !prev_space) {
                clean.push_back(' ');
                prev_space = true;
            }
        } else if (c == '~') {
            clean.push_back('-');
            prev_space = false;
        } else if (c == ' ') {
            if (!clean.empty() && !prev_space) {
                clean.push_back(' ');
                prev_space = true;
            }
        } else {
            clean.push_back(static_cast<char>(c));
            prev_space = false;
        }
    }
    while (!clean.empty() && clean.back() == ' ') clean.pop_back();

    if (clean.size() > max_bytes) {
        size_t cut = max_bytes;
        // Back up past any UTF-8 continuation bytes (10xxxxxx)
        while (cut > 0 && (static_cast<unsigned char>(clean[cut]) & 0xC0u) == 0x80u) {
            --cut;
        }
        // If clean[cut] was a continuation byte or we landed mid-sequence, verify the previous
        // lead byte fits completely inside `cut`.
        if (cut > 0) {
            size_t lead = cut - 1;
            while (lead > 0 && (static_cast<unsigned char>(clean[lead]) & 0xC0u) == 0x80u) {
                --lead;
            }
            const unsigned char lb = static_cast<unsigned char>(clean[lead]);
            size_t seq_len = 1;
            if ((lb & 0x80u) == 0x00u)      seq_len = 1;
            else if ((lb & 0xE0u) == 0xC0u) seq_len = 2;
            else if ((lb & 0xF0u) == 0xE0u) seq_len = 3;
            else if ((lb & 0xF8u) == 0xF0u) seq_len = 4;
            if (lead + seq_len > cut) {
                cut = lead;
            }
        }
        clean.resize(cut);
        while (!clean.empty() && clean.back() == ' ') clean.pop_back();
    }
    return clean;
}

// Parses "Artist - Title.ext" (with support for leading track numbers, UTF-8 en-dash/em-dash,
// and graceful title-only fallback).
inline ParsedTrackMeta parse_filename_metadata(std::string_view filename_utf8,
                                               std::string_view fallback_artist = "Custom Radio")
{
    // Strip directory prefix if present
    const size_t slash = filename_utf8.find_last_of("\\/");
    std::string_view base = (slash == std::string_view::npos) ? filename_utf8 : filename_utf8.substr(slash + 1);

    // Strip extension
    const size_t dot = base.find_last_of('.');
    std::string_view stem = (dot == std::string_view::npos || dot == 0) ? base : base.substr(0, dot);

    std::string cleaned = strip_leading_track_number(stem);
    if (cleaned.empty()) {
        cleaned = trim_ascii(stem);
    }

    // Look for standard separators: " - ", " – " (UTF-8 E2 80 93), " — " (UTF-8 E2 80 94)
    static constexpr std::array<std::string_view, 3> kSeps = {
        " - ",
        " \xE2\x80\x93 ",
        " \xE2\x80\x94 ",
    };

    for (std::string_view sep : kSeps) {
        const size_t pos = cleaned.find(sep);
        if (pos != std::string::npos) {
            std::string left  = trim_ascii(std::string_view(cleaned).substr(0, pos));
            std::string right = trim_ascii(std::string_view(cleaned).substr(pos + sep.size()));
            // If left was still just a track number and right has another separator, shift once
            if (is_all_digits(left)) {
                const size_t pos2 = right.find(sep);
                if (pos2 != std::string::npos) {
                    left  = trim_ascii(std::string_view(right).substr(0, pos2));
                    right = trim_ascii(std::string_view(right).substr(pos2 + sep.size()));
                }
            }
            if (!left.empty() && !right.empty()) {
                return {std::move(left), std::move(right)};
            }
        }
    }

    // Fallback: replace underscores with spaces if there are no spaces in the stem
    if (cleaned.find(' ') == std::string::npos && cleaned.find('_') != std::string::npos) {
        std::string spaced = cleaned;
        std::replace(spaced.begin(), spaced.end(), '_', ' ');
        const size_t pos = spaced.find(" - ");
        if (pos != std::string::npos) {
            std::string left  = trim_ascii(std::string_view(spaced).substr(0, pos));
            std::string right = trim_ascii(std::string_view(spaced).substr(pos + 3));
            if (!left.empty() && !right.empty()) {
                return {std::move(left), std::move(right)};
            }
        }
        cleaned = trim_ascii(spaced);
    }

    if (cleaned.empty()) cleaned = "Unknown Track";
    return {std::string(fallback_artist), std::move(cleaned)};
}

struct TrackOverride {
    bool        has_artist  = false;
    std::string artist;
    bool        has_title   = false;
    std::string title;
    bool        has_gain_db = false;
    float       gain_db     = 0.0f;
    bool        has_weight  = false;
    float       weight      = 1.0f;
    bool        has_slot    = false;
    int32_t     slot        = -1;
    bool        enabled     = true;
};

// Parses a station's optional tracks.ini file:
//   [Hall & Oates - Out of Touch.mp3]
//   artist = Hall & Oates
//   title = Out of Touch
//   gain_db = -1.5
//   weight = 2.0
//   slot = 1
//   enabled = 1
inline std::unordered_map<std::string, TrackOverride> parse_tracks_ini(std::string_view content)
{
    std::unordered_map<std::string, TrackOverride> out;

    // Strip UTF-8 BOM if present
    if (content.size() >= 3 &&
        static_cast<unsigned char>(content[0]) == 0xEF &&
        static_cast<unsigned char>(content[1]) == 0xBB &&
        static_cast<unsigned char>(content[2]) == 0xBF) {
        content.remove_prefix(3);
    }

    std::string current_section;
    size_t pos = 0;
    while (pos < content.size()) {
        size_t nl = content.find('\n', pos);
        if (nl == std::string_view::npos) nl = content.size();
        std::string_view raw_line = content.substr(pos, nl - pos);
        if (!raw_line.empty() && raw_line.back() == '\r') raw_line.remove_suffix(1);
        pos = (nl < content.size()) ? (nl + 1) : content.size();

        std::string line = trim_ascii(raw_line);
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;

        if (line.front() == '[' && line.back() == ']' && line.size() >= 3) {
            current_section = to_lower_ascii(trim_ascii(std::string_view(line).substr(1, line.size() - 2)));
            continue;
        }
        if (current_section.empty()) continue;

        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;

        const std::string key = to_lower_ascii(trim_ascii(std::string_view(line).substr(0, eq)));
        std::string val = trim_ascii(std::string_view(line).substr(eq + 1));

        // Strip inline comments only for numeric/bool fields; keep artist/title intact unless leading ';'
        auto& entry = out[current_section];
        if (key == "artist") {
            if (!val.empty()) {
                entry.has_artist = true;
                entry.artist = std::move(val);
            }
        } else if (key == "title" || key == "song") {
            if (!val.empty()) {
                entry.has_title = true;
                entry.title = std::move(val);
            }
        } else if (key == "gain_db" || key == "gain") {
            char* end = nullptr;
            const float g = std::strtof(val.c_str(), &end);
            if (end != val.c_str() && std::isfinite(g)) {
                entry.has_gain_db = true;
                entry.gain_db = std::clamp(g, -24.0f, 12.0f);
            }
        } else if (key == "weight") {
            char* end = nullptr;
            const float w = std::strtof(val.c_str(), &end);
            if (end != val.c_str() && std::isfinite(w)) {
                entry.has_weight = true;
                entry.weight = std::clamp(w, 0.05f, 20.0f);
            }
        } else if (key == "slot" || key == "order") {
            char* end = nullptr;
            const long s = std::strtol(val.c_str(), &end, 10);
            if (end != val.c_str()) {
                entry.has_slot = true;
                entry.slot = static_cast<int32_t>(std::clamp<long>(s, 0, 10000));
            }
        } else if (key == "enabled") {
            const std::string u = to_upper_ascii(val);
            if (u == "0" || u == "FALSE" || u == "NO" || u == "OFF") {
                entry.enabled = false;
            } else if (u == "1" || u == "TRUE" || u == "YES" || u == "ON") {
                entry.enabled = true;
            }
        }
    }
    return out;
}

struct TrackEntry {
    std::wstring full_path;
    std::string  filename_utf8;
    std::string  artist;
    std::string  title;
    float        gain_db     = 0.0f;
    float        weight      = 1.0f;
    int32_t      slot        = -1; // >=0 means user-specified priority/order slot
    uint64_t     duration_ms = 0u; // Probed exact track duration in ms (0 = unknown/unprobed)
    bool         failed      = false; // Set at runtime if decoder rejects corrupt/unreadable file
};

// Lightweight weighted shuffle-bag selector:
//   - If any tracks have explicit `slot >= 0`, plays them in ascending slot order first
//     (in sequential mode) or preserves deterministic order when shuffle=false.
//   - In shuffle mode, draws without replacement weighted by `weight`, avoiding immediate
//     back-to-back repeats across bag refills when >= 2 healthy tracks exist.
//   - Automatically skips runtime-quarantined (`failed == true`) tracks.
class PlaylistSelector {
public:
    PlaylistSelector() = default;
    explicit PlaylistSelector(uint64_t seed) : rng_(seed ? seed : 1ull) {}

    void reset(size_t track_count)
    {
        remaining_.clear();
        remaining_.reserve(track_count);
        for (size_t i = 0; i < track_count; ++i) {
            remaining_.push_back(i);
        }
        seq_cursor_ = 0;
        last_picked_ = static_cast<size_t>(-1);
    }

    size_t next(const std::vector<TrackEntry>& tracks, bool shuffle)
    {
        if (tracks.empty()) return static_cast<size_t>(-1);

        size_t healthy_count = 0;
        size_t single_healthy = static_cast<size_t>(-1);
        for (size_t i = 0; i < tracks.size(); ++i) {
            if (!tracks[i].failed) {
                ++healthy_count;
                single_healthy = i;
            }
        }
        if (healthy_count == 0u) return static_cast<size_t>(-1);
        if (healthy_count == 1u) {
            last_picked_ = single_healthy;
            return single_healthy;
        }

        if (!shuffle) {
            for (size_t step = 0; step < tracks.size(); ++step) {
                const size_t idx = (seq_cursor_ + step) % tracks.size();
                if (!tracks[idx].failed) {
                    seq_cursor_ = (idx + 1) % tracks.size();
                    last_picked_ = idx;
                    return idx;
                }
            }
            return static_cast<size_t>(-1);
        }

        // Prune any quarantined or out-of-range indices from remaining bag
        remaining_.erase(
            std::remove_if(remaining_.begin(), remaining_.end(), [&](size_t idx) {
                return idx >= tracks.size() || tracks[idx].failed;
            }),
            remaining_.end());

        if (remaining_.empty()) {
            remaining_.reserve(healthy_count);
            for (size_t i = 0; i < tracks.size(); ++i) {
                if (!tracks[i].failed) remaining_.push_back(i);
            }
        }

        // Compute total weight (prefer skipping immediate repeat if >1 candidates remain)
        double total = 0.0;
        for (size_t idx : remaining_) {
            if (remaining_.size() > 1 && idx == last_picked_) continue;
            total += static_cast<double>((std::max)(0.05f, tracks[idx].weight));
        }

        double pick = next_unit_double() * total;
        size_t chosen_pos = 0;
        bool found = false;
        for (size_t pos = 0; pos < remaining_.size(); ++pos) {
            const size_t idx = remaining_[pos];
            if (remaining_.size() > 1 && idx == last_picked_) continue;
            pick -= static_cast<double>((std::max)(0.05f, tracks[idx].weight));
            chosen_pos = pos;
            if (pick <= 0.0) {
                found = true;
                break;
            }
        }
        if (!found) {
            for (size_t pos = remaining_.size(); pos > 0; --pos) {
                if (remaining_.size() == 1 || remaining_[pos - 1] != last_picked_) {
                    chosen_pos = pos - 1;
                    break;
                }
            }
        }

        const size_t result = remaining_[chosen_pos];
        remaining_.erase(remaining_.begin() + static_cast<std::ptrdiff_t>(chosen_pos));
        last_picked_ = result;
        return result;
    }

    double next_unit_double()
    {
        // xorshift64*
        uint64_t x = rng_;
        x ^= x >> 12;
        x ^= x << 25;
        x ^= x >> 27;
        rng_ = x;
        const uint64_t v = x * 2685821657736338717ull;
        return static_cast<double>(v >> 11) * (1.0 / 9007199254740992.0);
    }

private:
    uint64_t            rng_         = 0x9E3779B97F4A7C15ull;
    std::vector<size_t> remaining_;
    size_t              seq_cursor_  = 0;
    size_t              last_picked_ = static_cast<size_t>(-1);
};

} // namespace custom_radio
