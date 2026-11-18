#pragma once

#include <array>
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
};

/// Transport state persisted in the project (SPEC §6.5, §12).
struct TransportModel {
    double bpm = 120.0;
    std::uint8_t time_sig_num = 4;
    std::uint8_t time_sig_den = 4;
    bool loop_enabled = false;
    double loop_start_beats = 0.0;
    double loop_end_beats = 16.0;

    bool operator==(const TransportModel&) const = default;
};

/// State of a loaded built-in or external plugin instance (SPEC §7, §12).
struct DeviceInstanceModel {
    std::uint32_t instance_id = 0;
    std::string plugin_id; ///< e.g. "builtin.basic_synth", "builtin.reverb", "builtin.delay"
    std::vector<std::pair<std::uint32_t, float>> params; ///< (param_id, normalized [0, 1])
    std::string state_b64;                               ///< Opaque state for external plugins (M4)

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

/// Single MIDI note inside a MIDI clip (times in beats relative to the clip start, SPEC CL-1).
struct MidiNote {
    std::uint32_t note_id = 0;
    std::uint8_t pitch = 60;     ///< MIDI note number [0..127]
    std::uint8_t velocity = 100; ///< MIDI velocity [1..127]
    double start_beat = 0.0;     ///< Offset from clip start (>= 0)
    double length_beats = 1.0;   ///< Duration in beats (> 0)

    bool operator==(const MidiNote&) const = default;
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
    std::string audio_path; ///< Relative or absolute WAV path (SPEC PS-3)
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

/// Source (`Instrument`, `Audio`) or `Aux` track in the project (SPEC §6.1, RO-1..RO-4).
struct TrackModel {
    static constexpr std::size_t kMaxInserts = 4;

    std::uint32_t track_id = 0;
    TrackCategory kind = TrackCategory::Instrument;
    std::string name = "Track";
    std::uint32_t color_rgba = 0xD49B3DFF;
    StripModel strip;
    std::optional<DeviceInstanceModel> instrument;
    std::array<std::optional<DeviceInstanceModel>, kMaxInserts> inserts{};
    std::vector<SendModel> sends;
    std::vector<ClipModel> clips;

    bool operator==(const TrackModel&) const = default;
};

/// Master bus state (SPEC §6.1 TR-4).
struct MasterModel {
    static constexpr std::size_t kMaxInserts = 4;

    StripModel strip;
    std::array<std::optional<DeviceInstanceModel>, kMaxInserts> inserts{};

    bool operator==(const MasterModel&) const = default;
};

/// Canonical in-memory project representation mutated exclusively via `CommandBus` (SPEC §4.3, §6).
struct ProjectModel {
    static constexpr int kCurrentFormatVersion = 1;

    int format_version = kCurrentFormatVersion;
    std::string title = "Untitled";
    TransportModel transport;
    std::vector<TrackModel> tracks;
    MasterModel master;

    std::uint32_t next_track_id = 1;
    std::uint32_t next_clip_id = 1;
    std::uint32_t next_note_id = 1;
    std::uint32_t next_instance_id = 1;

    [[nodiscard]] TrackModel* find_track(std::uint32_t track_id) noexcept;
    [[nodiscard]] const TrackModel* find_track(std::uint32_t track_id) const noexcept;

    [[nodiscard]] ClipModel* find_clip(std::uint32_t track_id, std::uint32_t clip_id) noexcept;
    [[nodiscard]] const ClipModel* find_clip(std::uint32_t track_id,
                                             std::uint32_t clip_id) const noexcept;

    bool operator==(const ProjectModel& other) const noexcept;
};

/// Builds the default "First Playable" demo song project (Lead Synth melody + Pluck Synth chords +
/// Aux Reverb + Aux Delay, 8 bars @ 120 BPM).
ProjectModel make_first_playable_demo_project();

} // namespace baccan::core
