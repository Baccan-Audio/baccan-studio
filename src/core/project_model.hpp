#pragma once

#include "core/tempo_map.hpp"

#include <array>
#include <filesystem>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace baccan::core {

/// Track categories in `ProjectModel` (mirrors `baccan::audio::TrackKind`, SPEC §6.1).
enum class TrackCategory : std::uint8_t {
    Instrument = 0,
    Audio = 1,
    Aux = 2,
    Group = 3, ///< M24: receives only through output assignment (D-016)
};

/// Transport state persisted in the project (SPEC §6.5, §12).
struct TransportModel {
    double bpm = 120.0;              ///< tempo at beat 0 (D-017)
    std::uint8_t time_sig_num = 4;   ///< signature at beat 0
    std::uint8_t time_sig_den = 4;
    bool loop_enabled = false;
    double loop_start_beats = 0.0;
    double loop_end_beats = 16.0;
    /// M25: tempo changes after beat 0 and signature changes after bar 1 (both sorted by beat).
    std::vector<TempoPoint> tempo_points;
    std::vector<SignaturePoint> signature_points;

    [[nodiscard]] TempoMap tempo_map() const {
        return TempoMap(bpm, tempo_points, time_sig_num, time_sig_den, signature_points);
    }

    bool operator==(const TransportModel&) const = default;
};

/// State of a loaded built-in or external plugin instance (SPEC §7, §12).
struct DeviceInstanceModel {
    std::uint32_t instance_id = 0;
    std::string plugin_id; ///< e.g. "builtin.basic_synth", "builtin.reverb", "builtin.delay"
    std::vector<std::pair<std::uint32_t, float>> params; ///< (param_id, normalized [0, 1])
    std::string state_b64;                               ///< Opaque state for external plugins (M4)
    /// M24 sidechain: an effect insert keyed from this Source track (its signal after the track's
    /// own inserts, before its fader); 0 = no external key. Only meaningful on FX inserts.
    std::uint32_t sidechain_track_id = 0;

    bool operator==(const DeviceInstanceModel&) const = default;
};

/// Send routing from a Source Track to an Aux Track (SPEC §6.2).
struct SendModel {
    std::uint32_t aux_track_id = 0;
    bool enabled = true;
    float gain_db = -6.0F;
    bool pre_fader = false;

    bool operator==(const SendModel&) const = default;
};

/// Largest glide offset either end of a note may have (4 octaves).
inline constexpr float kMaxGlideSemitones = 48.0F;

/// Single MIDI note inside a MIDI clip (times in beats relative to the clip start, SPEC CL-1).
struct MidiNote {
    std::uint32_t note_id = 0;
    std::uint8_t pitch = 60;     ///< MIDI note number [0..127]
    std::uint8_t velocity = 100; ///< MIDI velocity [1..127]
    double start_beat = 0.0;     ///< Offset from clip start (>= 0)
    double length_beats = 1.0;   ///< Duration in beats (> 0)
    /// M23 glide: the pitch moves in a straight line (in semitones, so exponentially in Hz) from
    /// `pitch + bend_start` at the note start to `pitch + bend_end` at its end, with no pitch-bend
    /// events or automation. Both 0 = an ordinary note. Range +-kMaxGlideSemitones.
    float bend_start = 0.0F;
    float bend_end = 0.0F;

    [[nodiscard]] bool has_glide() const noexcept { return bend_start != 0.0F || bend_end != 0.0F; }
    /// Offset in semitones `t` (0..1) of the way through the note.
    [[nodiscard]] float bend_at(double t) const noexcept {
        return bend_start + static_cast<float>(static_cast<double>(bend_end - bend_start) * t);
    }
    bool operator==(const MidiNote&) const = default;
};

/// M25 controller lanes inside a MIDI clip: a controller (CC number) or pitch bend drawn as a curve.
/// Values are normalized to [0, 1] (CC 0..127; pitch bend 0.5 = centre). Playback holds the last
/// value (events are only sent where the curve changes).
enum class ControllerKind : std::uint8_t {
    CC = 0,
    PitchBend = 1,
};

struct ControllerPoint {
    std::uint32_t point_id = 0;
    double beat = 0.0; ///< relative to the clip start
    float value = 0.0F;
    bool operator==(const ControllerPoint&) const = default;
};

struct ControllerLane {
    ControllerKind kind = ControllerKind::CC;
    std::uint8_t number = 1; ///< CC number (ignored for pitch bend)
    std::vector<ControllerPoint> points; ///< sorted by beat

    /// Curve value at `beat` (linear between points, held outside); nullopt for an empty lane.
    [[nodiscard]] std::optional<float> value_at(double beat) const noexcept {
        if (points.empty()) {
            return std::nullopt;
        }
        if (beat <= points.front().beat) {
            return points.front().value;
        }
        for (std::size_t i = 0; i + 1 < points.size(); ++i) {
            if (beat <= points[i + 1].beat) {
                const double span = points[i + 1].beat - points[i].beat;
                const double t = span <= 1e-12 ? 1.0 : (beat - points[i].beat) / span;
                return points[i].value + static_cast<float>(t) * (points[i + 1].value - points[i].value);
            }
        }
        return points.back().value;
    }
    [[nodiscard]] bool same_target(ControllerKind k, std::uint8_t n) const noexcept {
        return kind == k && (k == ControllerKind::PitchBend || number == n);
    }
    bool operator==(const ControllerLane&) const = default;
};

/// Decoded stereo audio buffer preloaded in RAM for an Audio Clip (SPEC CL-2).
struct AudioClipBuffer {
    std::uint32_t sample_rate = 48000;
    std::vector<float> samples_l;
    std::vector<float> samples_r;

    [[nodiscard]] std::size_t frame_count() const noexcept {
        return std::min(samples_l.size(), samples_r.size());
    }

    bool operator==(const AudioClipBuffer&) const = default;
};

enum class ClipKind : std::uint8_t {
    Midi = 0,
    Audio = 1,
};

/// Timeline clip residing on a Source Track (SPEC §6.4 CL-1, CL-2).
struct ClipModel {
    std::uint32_t clip_id = 0;
    ClipKind kind = ClipKind::Midi;
    std::string name = "Clip";
    double start_beat = 0.0;
    double length_beats = 4.0;
    std::vector<MidiNote> notes;
    std::vector<ControllerLane> controllers; ///< M25: CC and pitch-bend curves (MIDI clips only)
    std::string audio_path; ///< Relative or absolute WAV path (SPEC PS-3)
    /// Audio clips only: position inside the source file (in beats) that plays at `start_beat`.
    double source_offset_beats = 0.0;
    /// Audio clips (M16): source seconds played per timeline second (1 = original speed).
    double playback_rate = 1.0;
    /// true: time-stretch (keep pitch, `audio_buffer` pre-rendered); false: varispeed/transpose.
    bool preserve_pitch = true;
    /// Audio clips (M22): clip gain in dB and linear fades (timeline beats) applied identically by
    /// live playback and offline export.
    float gain_db = 0.0F;
    double fade_in_beats = 0.0;
    double fade_out_beats = 0.0;
    std::shared_ptr<const AudioClipBuffer> audio_buffer;

    bool operator==(const ClipModel& other) const noexcept;
};

/// Mixer channel strip parameters shared by Source, Aux and Master strips (SPEC §6.1).
struct StripModel {
    float gain_db = 0.0F;
    float pan = 0.0F;
    bool mute = false;
    bool solo = false;

    bool operator==(const StripModel&) const = default;
};

/// Target parameter kind for a track Automation Lane (M6).
enum class AutomationTargetKind : std::uint8_t {
    StripGain = 0,   ///< Normalized [0, 1] mapped to [-60.0 dB, +6.0 dB]
    StripPan = 1,    ///< Normalized [0, 1] mapped to [-1.0 L, +1.0 R]
    DeviceParam = 2, ///< Normalized [0, 1] plugin parameter (`slot_index` -1..3, `param_id`)
    SendGain = 3,    ///< M25: send level (`slot_index` = send index), same dB mapping as StripGain
};

/// Single breakpoint on an Automation Lane (M6).
struct AutomationPoint {
    std::uint32_t point_id = 0;
    double beat = 0.0;
    float value = 0.5F; ///< Normalized [0.0, 1.0]

    bool operator==(const AutomationPoint&) const = default;
};

/// Piecewise-linear automation curve attached to a track (M6).
struct AutomationLane {
    std::uint32_t lane_id = 0;
    AutomationTargetKind target_kind = AutomationTargetKind::StripGain;
    int slot_index = -1;        ///< -1 = Instrument, 0..3 = FX Insert (used when DeviceParam)
    std::uint32_t param_id = 0; ///< Parameter ID (used when DeviceParam)
    bool enabled = true;
    bool expanded = false;
    std::vector<AutomationPoint> points; ///< Sorted by `beat` ascending

    bool operator==(const AutomationLane&) const = default;
};

/// Evaluates an AutomationLane at `beat` via piecewise-linear interpolation (0 allocations).
[[nodiscard]] float evaluate_automation_lane(const AutomationLane& lane, double beat) noexcept;

/// Converts normalized [0, 1] automation value to strip gain in dB [-60.0, +6.0].
[[nodiscard]] constexpr float automation_norm_to_gain_db(float norm) noexcept {
    return -60.0F + norm * 66.0F;
}

/// Converts strip gain in dB [-60.0, +6.0] to normalized [0, 1] automation value.
[[nodiscard]] constexpr float gain_db_to_automation_norm(float gain_db) noexcept {
    return (gain_db + 60.0F) / 66.0F;
}

/// Converts normalized [0, 1] automation value to stereo pan [-1.0, +1.0].
[[nodiscard]] constexpr float automation_norm_to_pan(float norm) noexcept {
    return -1.0F + norm * 2.0F;
}

/// Converts stereo pan [-1.0, +1.0] to normalized [0, 1] automation value.
[[nodiscard]] constexpr float pan_to_automation_norm(float pan) noexcept {
    return (pan + 1.0F) * 0.5F;
}

/// Recording input of an Audio track (M17): engine inputs are numbered 0..7 (`in_1`..`in_8`).
struct TrackInputModel {
    int first_channel = 0;  ///< 0-based engine input
    bool stereo = true;     ///< stereo pair (first, first+1) or mono (duplicated L/R)
    bool monitor = false;   ///< hear the input through the track (FX, fader, sends)

    bool operator==(const TrackInputModel&) const = default;
};

/// Source (`Instrument`, `Audio`) or `Aux` track in the project (SPEC §6.1, RO-1..RO-4).
struct TrackModel {
    static constexpr std::size_t kMaxInserts = 4;

    std::uint32_t track_id = 0;
    TrackCategory kind = TrackCategory::Instrument;
    std::string name = "Track";
    std::uint32_t color_rgba = 0xD49B3DFF;
    bool armed = false;
    TrackInputModel input; ///< Audio tracks only (M17)
    StripModel strip;
    std::optional<DeviceInstanceModel> instrument;
    std::array<std::optional<DeviceInstanceModel>, kMaxInserts> inserts{};
    /// M24: where this strip's post-fader output goes: 0 = Master, otherwise a Group track.
    /// Aux strips always feed the Master (D-016).
    std::uint32_t output_track_id = 0;
    std::vector<SendModel> sends;
    std::vector<ClipModel> clips;
    std::vector<AutomationLane> automation_lanes;
    /// M24 freeze: the track plays `frozen_clips` (audio rendered after the instrument and inserts,
    /// before the fader) instead of running its instrument and inserts; `clips` stay untouched but
    /// the CommandBus refuses to edit the clips and devices of a frozen track until it is unfrozen.
    bool frozen = false;
    std::vector<ClipModel> frozen_clips;

    /// Source tracks (Instrument / Audio) hold clips and an instrument or input.
    [[nodiscard]] bool is_source() const noexcept {
        return kind == TrackCategory::Instrument || kind == TrackCategory::Audio;
    }
    /// Tracks that can send to an Aux and be routed to a Group: Source and Group tracks.
    [[nodiscard]] bool can_route_output() const noexcept { return kind != TrackCategory::Aux; }

    bool operator==(const TrackModel&) const = default;
};

/// Master bus state (SPEC §6.1 TR-4).
struct MasterModel {
    static constexpr std::size_t kMaxInserts = 4;

    StripModel strip;
    std::array<std::optional<DeviceInstanceModel>, kMaxInserts> inserts{};

    bool operator==(const MasterModel&) const = default;
};

/// Named section marker on the Timeline (M14): "Intro", "Chorus", …
struct MarkerModel {
    std::uint32_t marker_id = 0;
    double beat = 0.0;
    std::string name = "Marker";
    std::uint32_t color_rgba = 0xE0A030FF;

    bool operator==(const MarkerModel&) const = default;
};

/// M25 MIDI learn: a hardware controller (CC number, optional channel) bound to a parameter. The
/// target uses the same identity as an automation lane (`kind`, `track_id`, `slot_index`,
/// `param_id`); `track_id` 0 is the Master (fader, pan, inserts). Values are absolute (CC 0..127 ->
/// the parameter's 0..1).
struct MidiMappingModel {
    std::uint32_t mapping_id = 0;
    std::uint8_t cc = 0;
    std::int8_t channel = -1; ///< 0..15, -1 = any channel
    AutomationTargetKind kind = AutomationTargetKind::DeviceParam;
    std::uint32_t track_id = 0;
    int slot_index = -1;
    std::uint32_t param_id = 0;

    [[nodiscard]] bool same_target(const MidiMappingModel& o) const noexcept {
        return kind == o.kind && track_id == o.track_id && slot_index == o.slot_index &&
               (kind != AutomationTargetKind::DeviceParam || param_id == o.param_id);
    }
    bool operator==(const MidiMappingModel&) const = default;
};

/// Canonical in-memory project representation mutated exclusively via `CommandBus` (SPEC §4.3, §6).
struct ProjectModel {
    static constexpr int kCurrentFormatVersion = 1;

    int format_version = kCurrentFormatVersion;
    std::string title = "Untitled";
    TransportModel transport;
    std::vector<TrackModel> tracks;
    MasterModel master;
    std::vector<MarkerModel> markers; ///< Sorted by beat (M14)
    std::vector<MidiMappingModel> midi_mappings; ///< M25 MIDI learn

    /// Folder the project was loaded from: relative `audio_path`s resolve against it when a
    /// container is saved (M21). Not serialized and ignored by `operator==`.
    std::filesystem::path source_dir;

    std::uint32_t next_track_id = 1;
    std::uint32_t next_clip_id = 1;
    std::uint32_t next_note_id = 1;
    std::uint32_t next_instance_id = 1;
    std::uint32_t next_lane_id = 1;
    std::uint32_t next_point_id = 1;
    std::uint32_t next_marker_id = 1;
    std::uint32_t next_mapping_id = 1;

    [[nodiscard]] MarkerModel* find_marker(std::uint32_t marker_id) noexcept;
    [[nodiscard]] const MarkerModel* find_marker(std::uint32_t marker_id) const noexcept;

    [[nodiscard]] TrackModel* find_track(std::uint32_t track_id) noexcept;
    [[nodiscard]] const TrackModel* find_track(std::uint32_t track_id) const noexcept;

    /// M24: true if routing `track_id`'s output to `output_id` (0 = Master) would be a valid edge:
    /// both exist, the target is a Group, and no Group chain loops back to `track_id`.
    [[nodiscard]] bool can_route_to(std::uint32_t track_id, std::uint32_t output_id) const noexcept;

    /// M24: true if an insert on `track_id` (0 = Master) may be keyed from `key_track_id`: the key
    /// is an existing Source track other than `track_id`, and the sidechain edges between Source
    /// tracks stay acyclic (a Source track processed after its key, never the other way round).
    [[nodiscard]] bool can_sidechain(std::uint32_t track_id, std::uint32_t key_track_id) const noexcept;

    /// M24: drops invalid routing (unknown / non-group targets, loops, Aux outputs) and invalid
    /// sidechain keys back to "none" / Master.
    /// Returns true if anything changed. Used after loading untrusted project data.
    bool sanitize_routing() noexcept;

    [[nodiscard]] ClipModel* find_clip(std::uint32_t track_id, std::uint32_t clip_id) noexcept;
    [[nodiscard]] const ClipModel* find_clip(std::uint32_t track_id,
                                             std::uint32_t clip_id) const noexcept;

    [[nodiscard]] AutomationLane* find_automation_lane(std::uint32_t track_id,
                                                       std::uint32_t lane_id) noexcept;
    [[nodiscard]] const AutomationLane* find_automation_lane(std::uint32_t track_id,
                                                             std::uint32_t lane_id) const noexcept;

    bool operator==(const ProjectModel& other) const noexcept;
};

/// Builds the default "First Playable" demo song project (Lead Synth melody + Pluck Synth chords +
/// Aux Reverb + Aux Delay, 8 bars @ 120 BPM).
ProjectModel make_first_playable_demo_project();

} // namespace baccan::core
