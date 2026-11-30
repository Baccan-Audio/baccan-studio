#pragma once

#include "core/project_model.hpp"
#include "core/tempo_map.hpp"

#include <cstddef>
#include <optional>

/// Audio clips and the project tempo (D-022): which source second a clip plays at a timeline
/// position, the time warp a followed clip is stretched along, and the tempo audio was made at.
/// This is the one place with that arithmetic: the engine, offline renders, Baccan Tune and the
/// Timeline all go through it.
namespace baccan::core {

/// True for an audio clip that follows the project tempo.
[[nodiscard]] bool clip_follows_tempo(const ClipModel& clip) noexcept;

/// How an audio clip's timeline maps onto its source (the file at its own speed). Immutable once
/// built; the queries allocate nothing, so the audio thread may use an instance the execution plan
/// owns.
class ClipTimeline {
public:
    ClipTimeline(const ClipModel& clip, const TempoMap& project);

    /// Source second heard at timeline second `timeline_s`. Pass the same `hint` (start at 0) while
    /// the times increase. Not clamped to the audio.
    [[nodiscard]] double source_at_timeline(double timeline_s, std::size_t& hint) const noexcept;
    [[nodiscard]] double source_at_timeline(double timeline_s) const noexcept {
        std::size_t hint = 0;
        return source_at_timeline(timeline_s, hint);
    }
    [[nodiscard]] double source_at_beat(double beat) const noexcept;
    /// The timeline second at which source second `source_s` is heard.
    [[nodiscard]] double timeline_at_source(double source_s) const noexcept;
    [[nodiscard]] bool follows() const noexcept { return follows_; }
    /// Timeline seconds of the clip start.
    [[nodiscard]] double start_seconds() const noexcept { return start_s_; }

private:
    TempoMap project_;
    TempoMap source_{120.0};
    bool follows_ = false;
    double start_beat_ = 0.0;
    double start_s_ = 0.0;
    double offset_beats_ = 0.0; ///< followed: source beat at the clip start
    double offset_s_ = 0.0;     ///< natural: source second at the clip start
    double rate_ = 1.0;         ///< natural: source seconds per timeline second
};

/// The time warp of a followed clip: how many seconds after "source second 0" each source second is
/// heard. It does not depend on the clip's trim or length, so the pieces of a split share one warp
/// (and one rendering), and with a constant tempo every clip of one source does.
class ClipWarp {
public:
    ClipWarp() = default; ///< identity
    /// `source_seconds` is the length of the source audio.
    ClipWarp(const ClipModel& clip, const TempoMap& project, double source_seconds);

    [[nodiscard]] double output_at_source(double source_s) const noexcept {
        std::size_t hint = 0;
        return output_at_source(source_s, hint);
    }
    /// The same for sequential reads: pass the same `hint` (start at 0) to keep each call cheap.
    [[nodiscard]] double output_at_source(double source_s, std::size_t& hint) const noexcept;
    [[nodiscard]] double source_at_output(double output_s) const noexcept;
    [[nodiscard]] double source_seconds() const noexcept { return duration_s_; }
    [[nodiscard]] double output_seconds() const noexcept { return output_at_source(duration_s_); }
    /// The source plays at its own speed throughout: nothing to stretch.
    [[nodiscard]] bool identity() const noexcept;
    /// Source seconds per output second when it is the same everywhere, else 0.
    [[nodiscard]] double constant_ratio() const noexcept { return ratio_; }
    /// True when both warps give the same rendering of the same source.
    [[nodiscard]] bool same_as(const ClipWarp& other) const noexcept;

private:
    TempoMap source_{120.0};
    TempoMap project_{120.0};
    double anchor_beat_ = 0.0; ///< timeline beat of source second 0
    double anchor_s_ = 0.0;
    double duration_s_ = 0.0;
    double ratio_ = 1.0;
};

/// The tempo of audio that is `duration_s` long, whose first sample lies at timeline second `zero_s`
/// of `project` and that advances `rate` source seconds per timeline second there: what a recording
/// or a render of the project is (`rate` 1), or what a stretched clip implies about its source.
[[nodiscard]] SourceTempo source_tempo_from_project(const TempoMap& project, double zero_s, double duration_s,
                                                    double rate = 1.0);

/// The source tempo of audio made from other audio (the Audio Editor): `cut_s` seconds are taken off
/// the front, then `removed_s` seconds from `begin_s` (of what is left) are replaced by `inserted_s`
/// seconds of other audio, which is taken to be at the tempo of the place it goes into. Tempo changes
/// stay on the audio they were on. A constant or unknown tempo stays as it is.
[[nodiscard]] SourceTempo edited_source_tempo(const SourceTempo& tempo, double cut_s, double begin_s = 0.0,
                                              double removed_s = 0.0, double inserted_s = 0.0);

/// Marks `clip` (audio at its own speed, first sample at `clip.start_beat`) as made at the project
/// tempo: it follows the tempo from now on, keeping the pitch.
void follow_project_tempo_from_start(ClipModel& clip, const TempoMap& project);

/// A change of the tempo settings of an audio clip; unset fields stay as they are.
struct ClipTempoChange {
    std::optional<bool> follow_tempo{};
    std::optional<bool> preserve_pitch{};
    std::optional<double> source_bpm{}; ///< a constant tempo of the source, set by hand
    [[nodiscard]] bool empty() const noexcept { return !follow_tempo && !preserve_pitch && !source_bpm; }
};

/// Applies `change` to an audio clip. The clip keeps playing the same part of its source: when the
/// way beats map onto the source changes, its offset, length and fades are expressed anew. One
/// exception: switching on, if the clip's beats counted at the source tempo end exactly where the
/// file ends (a take recorded at that tempo, whatever the project is at now), it keeps those beats.
/// - Follow on, source tempo unknown: the clip is taken to sound right now (the project tempo, or
///   that tempo divided by the clip's speed), so nothing changes audibly until the tempo does.
/// - Follow off: the source plays at its own speed (a stretched clip returns to speed 1).
/// Returns false, changing nothing, for other clips or when there is nothing to change.
bool apply_clip_tempo_change(ClipModel& clip, const TempoMap& project, const ClipTempoChange& change);

/// A clip with its own speed stores its offset in beats at the base tempo, which stands for a time in
/// the file. After an edit that changed the base tempo (`before` -> `after`) this expresses the same
/// times anew, so trimmed clips keep playing the same audio. Called by the CommandBus.
void keep_natural_source_offsets(const ProjectModel& before, ProjectModel& after);

} // namespace baccan::core
