// Baccan Tune - the user-facing note detection settings of a clip (the Pitch Editor's "Sensitivity"
// presets and its Advanced section), and the audible stretches that no note covers ("unpitched"
// regions). Pure C++20, offline, deterministic.
#pragma once

#include "tune/analysis.hpp"
#include "tune/types.hpp"

#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace baccan::tune {

enum class DetectionPreset : std::uint8_t { Strict = 0, Normal, Sensitive, Custom };
inline constexpr int kDetectionPresetCount = 4;

[[nodiscard]] const char* detection_preset_name(DetectionPreset preset) noexcept; ///< "Sensitive"
[[nodiscard]] const char* detection_preset_slug(DetectionPreset preset) noexcept; ///< "sensitive"
[[nodiscard]] const char* detection_preset_help(DetectionPreset preset) noexcept;
[[nodiscard]] std::optional<DetectionPreset> parse_detection_preset(std::string_view slug) noexcept;

/// What the user can set about the detection of one clip. The defaults are the "Normal" preset, which
/// is exactly the analysis Baccan Tune always made (`AnalysisSettings{}`).
struct DetectionSettings {
    float min_note_seconds = 0.06F;    ///< shorter pitched stretches are not notes (0.02 .. 0.5)
    float unvoiced_bias = 1.0F;        ///< > 1 calls fewer frames voiced, < 1 more (0.005 .. 4; below about 0.05 it starts to matter)
    float min_level_db = -60.0F;       ///< quieter frames are never voiced (-90 .. -20 dBFS)
    float split_cents = 70.0F;         ///< a pitch step this large splits a note (20 .. 300)
    float merge_cents = 45.0F;         ///< neighbours closer than this become one note (10 .. 290, < split)
    float edge_extend_seconds = 0.04F; ///< how far a note grows into the quiet audio around it (0 .. 0.2)
    float edge_level_db = 14.0F;       ///< ... while the level stays within this many dB of the note (3 .. 40)

    bool operator==(const DetectionSettings&) const = default;
    /// Exactly the Normal preset (what an old project or an unset clip uses).
    [[nodiscard]] bool is_default() const noexcept { return *this == DetectionSettings{}; }
};

struct DetectionRange {
    float min;
    float max;
};
/// Valid range of each field, in the order of the struct (for UIs, MCP and `clamp`).
[[nodiscard]] DetectionRange detection_range(int field) noexcept;
inline constexpr int kDetectionFieldCount = 7;
[[nodiscard]] const char* detection_field_slug(int field) noexcept; ///< "min_note_seconds" ...

/// Keeps every field in range and merge_cents below split_cents.
[[nodiscard]] DetectionSettings clamp(DetectionSettings settings) noexcept;

[[nodiscard]] DetectionSettings detection_preset(DetectionPreset preset) noexcept;
/// The preset these settings equal, or Custom.
[[nodiscard]] DetectionPreset preset_of(const DetectionSettings& settings) noexcept;

/// The analysis settings for these detection settings (everything else stays at its default).
[[nodiscard]] AnalysisSettings to_analysis_settings(const DetectionSettings& settings) noexcept;
/// The detection settings carried by analysis settings (the inverse of `to_analysis_settings`).
[[nodiscard]] DetectionSettings detection_from(const AnalysisSettings& settings) noexcept;

/// Audible stretches of the recording that no note covers: frames at least as loud as the detection's
/// minimum level and no more than 45 dB under the recording's loud parts (95th percentile), joined
/// over gaps up to 40 ms, at least 30 ms long, cut where a note begins or ends. Times are seconds of
/// the analysed buffer, ordered, never overlapping a note.
[[nodiscard]] std::vector<std::pair<double, double>>
find_unpitched_regions(const std::vector<PitchFrame>& frames, double hop_seconds, const std::vector<Note>& notes,
                       const DetectionSettings& settings);
/// The same with the covered spans given directly (ordered [start, end) pairs, seconds; frame k is
/// centred on k * hop_seconds).
[[nodiscard]] std::vector<std::pair<double, double>>
find_unpitched_regions(const std::vector<PitchFrame>& frames, double hop_seconds,
                       const std::vector<std::pair<double, double>>& covered, const DetectionSettings& settings);

} // namespace baccan::tune
