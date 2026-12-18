#pragma once

#include "core/clip_tempo.hpp"
#include "core/harmony_analysis.hpp"
#include "core/project_model.hpp"
#include "tune/edit.hpp"

#include <nlohmann/json_fwd.hpp>

#include <memory>

/// Baccan Tune glue between the project model and `baccan::tune` (the edit model itself lives in
/// `tune/edit.hpp`): how a clip's timeline maps onto its source recording, and the project JSON.
namespace baccan::core {

/// How an audio clip's timeline maps onto its source recording. All Tune times are seconds of the
/// source; this is the one place that converts them, matching what the engine plays
/// (`clip_read_params`, D-017; `ClipTimeline` for clips that follow the tempo, D-022).
struct ClipTuneMap {
    double clip_start_s = 0.0;  ///< timeline second the clip starts at
    double clip_length_s = 0.0; ///< timeline seconds
    double rate = 1.0;          ///< source seconds played per timeline second
    double offset_s = 0.0;      ///< source second that plays at the clip start
    /// Source seconds per second of `ClipModel::audio_buffer` (the buffer that is analysed): the
    /// rate for a time-stretched (keep-pitch) clip, whose buffer is already rendered, else 1.
    double buffer_scale = 1.0;
    /// What playback adds to the source pitch (semitones): non-zero only for varispeed clips.
    double transpose_semitones = 0.0;
    double source_duration_s = 0.0; ///< length of the source recording (0 without audio)
    /// Set for a clip that follows the tempo, whose speed can change inside it: the conversions below
    /// are then exact through this, while `rate` and `offset_s` describe the clip as a whole (its
    /// average speed).
    std::shared_ptr<const ClipTimeline> follow;

    [[nodiscard]] double source_at_timeline(double timeline_s) const noexcept {
        return follow != nullptr ? follow->source_at_timeline(timeline_s)
                                 : (timeline_s - clip_start_s) * rate + offset_s;
    }
    [[nodiscard]] double timeline_at_source(double source_s) const noexcept {
        return follow != nullptr ? follow->timeline_at_source(source_s)
                                 : clip_start_s + (source_s - offset_s) / rate;
    }
    [[nodiscard]] double source_at_beat(const TempoMap& map, double beat) const noexcept {
        return source_at_timeline(map.seconds_at(beat));
    }
    [[nodiscard]] double beat_at_source(const TempoMap& map, double source_s) const noexcept {
        return map.beat_at_seconds(timeline_at_source(source_s));
    }
    /// The part of the source the clip plays: [window_start, window_end] in source seconds.
    [[nodiscard]] double window_start() const noexcept;
    [[nodiscard]] double window_end() const noexcept;
};

[[nodiscard]] ClipTuneMap clip_tune_map(const ClipModel& clip, const TempoMap& map);

/// The one conversion from the harmony analysis' key to Baccan Tune's scale (D-021): major to
/// `Major`, minor to `NaturalMinor` (the analysis also counts a raised seventh as part of a minor
/// key; the harmony voices get it from the chords when they follow them).
[[nodiscard]] tune::Scale tune_scale_of(const MusicalKey& key) noexcept;
/// The pitch classes of an analysed chord: bit n set = pitch class n (0 = C); 0 for "N.C.".
[[nodiscard]] std::uint16_t chord_pitch_mask(const ChordSpan& chord) noexcept;

/// The `"pitch_edit"` object of an audio clip in the project file (defaults are not written).
[[nodiscard]] nlohmann::json pitch_edit_to_json(const tune::PitchEdit& edit);
/// Detection settings as JSON (`preset` plus every value) and back: a named preset (not "custom")
/// sets the values first, the values given override it; everything is clamped. Shared by the project
/// file and the MCP tools.
[[nodiscard]] nlohmann::json detection_to_json(const tune::DetectionSettings& settings);
[[nodiscard]] tune::DetectionSettings detection_from_json(const nlohmann::json& json, tune::DetectionSettings base);
/// Reads it back (values are clamped and repaired); null when `json` is not an object.
[[nodiscard]] std::shared_ptr<const tune::PitchEdit> pitch_edit_from_json(const nlohmann::json& json);

} // namespace baccan::core
