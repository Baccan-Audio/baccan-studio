#pragma once

#include "core/tempo_map.hpp"
#include "tune/edit.hpp"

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

/// Clean-up applied to a sample when it is loaded into a slot (Stage 2.5, `sample_processing.hpp`).
/// Non-destructive: the project keeps the original audio and re-applies it when loading.
struct SampleProcessing {
    bool remove_dc = false;
    bool trim_silence = false;
    bool normalize = false;
    bool fade = false;

    [[nodiscard]] bool any() const noexcept {
        return remove_dc || trim_silence || normalize || fade;
    }
    bool operator==(const SampleProcessing&) const = default;
};

/// Pads of the drum machine (`baccan.drums`) that can hold a sample.
inline constexpr std::uint32_t kDrumSampleSlots = 16;
inline constexpr std::string_view kDrumMachineId = "baccan.drums";
/// Zones of Baccan Sampler (`baccan.sampler`): each is a sample slot with a mapping.
inline constexpr std::uint32_t kSamplerMaxZones = 512;
inline constexpr std::string_view kSamplerId = "baccan.sampler";

/// How a sampler zone repeats (the values match `baccan::sampler::LoopMode`).
enum class ZoneLoop : std::uint8_t {
    Off = 0,
    Forward = 1,      ///< repeats the loop for as long as the voice sounds
    UntilRelease = 2, ///< repeats while the note is held, then plays on to the end
};

/// The preset player (`baccan.player`, docs/PLAYER.md). The id stays whatever it is called.
inline constexpr std::string_view kPlayerId = "baccan.player";
inline constexpr const char* kPlayerName = "Baciccia"; ///< the shown name, in one place
/// Zones of one player instrument: the largest SFZ programs met have about 9000 regions.
inline constexpr std::uint32_t kPlayerMaxZones = 16384;

/// The amplitude envelope of a zone that brings its own (times in seconds).
struct ZoneEnvelope {
    float attack_s = 0.0F;
    float hold_s = 0.0F;
    float decay_s = 0.0F;
    float sustain = 1.0F; ///< 0 .. 1
    float release_s = 0.03F;

    bool operator==(const ZoneEnvelope&) const = default;
};

/// Mapping and playback of one sampler zone (docs/SAMPLER.md). Positions are frames of the sample's
/// file; 0 for `end` and `loop_end` means "the end". The drum machine's pads do not use it.
struct SampleZone {
    std::uint8_t key_low = 0;
    std::uint8_t key_high = 127;
    std::uint8_t root_key = 60; ///< the key that plays the sample at its own pitch
    std::uint8_t velocity_low = 1;
    std::uint8_t velocity_high = 127;
    bool key_track = true; ///< false: every key plays at the root pitch

    float tune_cents = 0.0F; ///< -4800 .. +4800
    float gain_db = 0.0F;    ///< -48 .. +24
    float pan = 0.0F;        ///< -1 .. +1

    std::uint64_t start = 0;
    std::uint64_t end = 0;
    ZoneLoop loop = ZoneLoop::Off;
    std::uint64_t loop_start = 0;
    std::uint64_t loop_end = 0;
    float crossfade_ms = 0.0F; ///< 0 .. 1000, blended at the loop point
    bool one_shot = false;     ///< plays to the end whatever the note length
    bool reverse = false;

    std::uint8_t choke_group = 0; ///< non-zero: a new note of the group silences the earlier ones
    std::uint8_t rr_group = 0;    ///< non-zero: matching zones of the group take turns (round robin)

    // Used by instruments loaded from a sound pack or an SFZ file; the sampler window leaves them be.
    std::optional<ZoneEnvelope> envelope{}; ///< nullopt: the instrument's envelope
    std::uint32_t group = 0;              ///< exclusive group (ignored when `choke_group` is set)
    std::uint32_t off_by = 0;             ///< a new note of that group silences this zone
    bool off_release = false;             ///< silenced voices run their release
    std::uint16_t sequence_length = 1;    ///< round robin by count: this zone plays one note in so many,
    std::uint16_t sequence_position = 1;  ///< namely this one (from 1)
    float random_low = 0.0F;              ///< random layers: plays when the note's number is in
    float random_high = 1.0F;             ///< [low, high)
    float velocity_track = -1.0F;         ///< velocity sensitivity 0 .. 1; negative: the instrument's

    bool operator==(const SampleZone&) const = default;
};

/// Who made a sample and under which terms (D-025). Kept with every sample in the project and shown
/// by the instruments; Baccan credits the original authors, whatever the licence asks.
struct SampleCredit {
    std::string author;
    std::string source;  ///< where it comes from: a URL, a collection, "Recorded in Baccan Studio"
    std::string licence; ///< e.g. "CC0 1.0"

    [[nodiscard]] bool empty() const noexcept { return author.empty() && source.empty() && licence.empty(); }
    bool operator==(const SampleCredit&) const = default;
};

/// Audio assigned to one sample slot of a device (a drum pad, a sampler zone).
struct SampleSlotModel {
    std::uint32_t slot = 0; ///< pad index, or the id of a sampler zone
    std::string name;       ///< shown to the user (file name)
    std::string audio_path; ///< source file, as for audio clips (embedded in containers)
    SampleProcessing processing; ///< drum pads only: sampler zones play the file as it is
    std::shared_ptr<const AudioClipBuffer> source; ///< decoded file; null when it cannot be read
    std::shared_ptr<const AudioClipBuffer> buffer; ///< what plays: `source` after `processing`
    SampleZone zone;                               ///< sampler zones only
    SampleCredit credit;

    [[nodiscard]] bool missing() const noexcept { return buffer == nullptr; }
    /// The decoded audio is derived from the file, so it does not take part.
    bool operator==(const SampleSlotModel& other) const noexcept {
        return slot == other.slot && name == other.name && audio_path == other.audio_path &&
               processing == other.processing && zone == other.zone && credit == other.credit;
    }
};

/// Parameter values an instrument suggests, by parameter id (normalized).
struct InstrumentPreset {
    std::string name;
    std::vector<std::pair<std::uint32_t, float>> params;

    bool operator==(const InstrumentPreset&) const = default;
};

/// Where the player's loaded instrument came from, and what its authors say. The project carries it
/// together with the zones and their audio, so that it stays complete without the pack.
struct SoundReference {
    std::string origin;          ///< "pack" or "sfz"
    std::string pack_id;         ///< empty for an SFZ file
    std::string pack_name;       ///< for an SFZ file: its library, when known
    std::string pack_version;
    std::string instrument_id;
    std::string instrument_name;
    std::string category;
    std::string path;            ///< the SFZ file or the pack folder it was loaded from
    std::vector<std::string> authors;
    std::string source;          ///< URL or description
    std::string source_version;  ///< commit or version
    std::string licence;
    std::vector<std::string> requests; ///< what the authors ask of users, shown with the credits
    std::vector<std::string> notes;    ///< what the import could not reproduce
    std::vector<InstrumentPreset> presets;

    bool operator==(const SoundReference&) const = default;
};

/// The zones of a loaded player instrument: never changed, only replaced, and shared between the
/// project and its undo steps, so that thousands of zones cost nothing to keep.
using SoundBank = std::shared_ptr<const std::vector<SampleSlotModel>>;

/// State of a loaded built-in or external plugin instance (SPEC §7, §12).
struct DeviceInstanceModel {
    std::uint32_t instance_id = 0;
    std::string plugin_id; ///< e.g. "builtin.basic_synth", "builtin.reverb", "builtin.delay"
    std::vector<std::pair<std::uint32_t, float>> params; ///< (param_id, normalized [0, 1])
    std::string state_b64;                               ///< Opaque state for external plugins (M4)
    /// M24 sidechain: an effect insert keyed from this Source track (its signal after the track's
    /// own inserts, before its fader); 0 = no external key. Only meaningful on FX inserts.
    std::uint32_t sidechain_track_id = 0;
    /// Samples loaded into the device's slots (drum pads, sampler zones), sorted by slot, at most
    /// one per slot.
    std::vector<SampleSlotModel> samples{};
    /// The preset player only: the instrument its zones belong to.
    std::optional<SoundReference> sound{};
    SoundBank bank{}; ///< the preset player only: its zones, sorted by id (`samples` stays empty)
    /// An effect insert that passes its input through untouched (the editor frame's power button,
    /// `plugin_set_bypass`). Instruments are never bypassed: a track is muted instead.
    bool bypassed = false;
    /// A/B compare (the editor frame): the parameters of the other setting, empty until the first
    /// switch, and which of the two `params` holds ('A' or 'B'). A switch swaps them in one undo step.
    std::vector<std::pair<std::uint32_t, float>> compare_params{};
    char compare_slot = 'A';

    /// The device's sample slots wherever they are kept.
    [[nodiscard]] const std::vector<SampleSlotModel>& slots() const noexcept {
        return bank != nullptr ? *bank : samples;
    }
    [[nodiscard]] const SampleSlotModel* find_sample(std::uint32_t slot) const noexcept {
        for (const SampleSlotModel& s : slots()) {
            if (s.slot == slot) {
                return &s;
            }
        }
        return nullptr;
    }

    bool operator==(const DeviceInstanceModel& other) const noexcept {
        return instance_id == other.instance_id && plugin_id == other.plugin_id && params == other.params &&
               state_b64 == other.state_b64 && sidechain_track_id == other.sidechain_track_id && sound == other.sound &&
               (bank == other.bank || slots() == other.slots()) && samples == other.samples &&
               bypassed == other.bypassed && compare_params == other.compare_params &&
               compare_slot == other.compare_slot;
    }
};

/// True for devices whose pads can hold samples.
[[nodiscard]] inline bool has_drum_sample_slots(const DeviceInstanceModel& device) noexcept {
    return device.plugin_id == kDrumMachineId;
}

/// True for Baccan Sampler.
[[nodiscard]] inline bool is_sampler(const DeviceInstanceModel& device) noexcept {
    return device.plugin_id == kSamplerId;
}

/// True for the preset player.
[[nodiscard]] inline bool is_player(const DeviceInstanceModel& device) noexcept {
    return device.plugin_id == kPlayerId;
}

/// True for the instruments of the sampling engine: their slots are zones.
[[nodiscard]] inline bool plays_sample_zones(const DeviceInstanceModel& device) noexcept {
    return is_sampler(device) || is_player(device);
}

/// Number of sample slots a device can hold in the project (0: it holds no samples).
[[nodiscard]] inline std::uint32_t sample_slot_capacity(const DeviceInstanceModel& device) noexcept {
    if (has_drum_sample_slots(device)) {
        return kDrumSampleSlots;
    }
    return is_sampler(device) ? kSamplerMaxZones : (is_player(device) ? kPlayerMaxZones : 0U);
}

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

/// M25 controller lanes inside a MIDI clip: a controller (CC number), pitch bend or (M26) channel
/// pressure drawn as a curve.
/// Values are normalized to [0, 1] (CC 0..127; pitch bend 0.5 = centre). Playback holds the last
/// value (events are only sent where the curve changes).
enum class ControllerKind : std::uint8_t {
    CC = 0,
    PitchBend = 1,
    ChannelPressure = 2, ///< M26: channel aftertouch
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
        return kind == k && (k != ControllerKind::CC || number == n);
    }
    bool operator==(const ControllerLane&) const = default;
};

enum class ClipKind : std::uint8_t {
    Midi = 0,
    Audio = 1,
};

/// Audio clips: the tempo the source audio was made at (D-022). Beats and seconds are counted from
/// the first sample of the source.
struct SourceTempo {
    double bpm = 0.0; ///< tempo at the first sample; 0 = unknown (a file nobody has described)
    /// Later changes, in beats from the first sample (audio recorded or rendered across tempo changes).
    std::vector<TempoPoint> points;

    [[nodiscard]] bool known() const noexcept { return bpm > 0.0; }
    [[nodiscard]] TempoMap map() const { return TempoMap(bpm, points, 4, 4, {}); }
    bool operator==(const SourceTempo&) const = default;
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
    /// Audio clips only: position inside the source that plays at `start_beat`. A clip that follows
    /// the tempo counts it in the beats of `source_tempo`; any other clip in beats at the project's
    /// base tempo (D-017), i.e. a time in the source file.
    double source_offset_beats = 0.0;
    /// Audio clips (M16): source seconds played per timeline second (1 = original speed). Always 1
    /// for a clip that follows the tempo.
    double playback_rate = 1.0;
    /// true: time-stretch (keep pitch); false: varispeed/transpose (the pitch follows the speed).
    bool preserve_pitch = true;
    /// Audio clips (D-022): the source advances one beat of `source_tempo` per timeline beat, so the
    /// clip keeps its musical position and length when the project tempo changes. Needs a known
    /// `source_tempo`; `audio_buffer` then holds the source at its own speed.
    bool follow_tempo = false;
    SourceTempo source_tempo;
    /// Audio clips (M22): clip gain in dB and linear fades (timeline beats) applied identically by
    /// live playback and offline export.
    float gain_db = 0.0F;
    double fade_in_beats = 0.0;
    double fade_out_beats = 0.0;
    /// Deactivated: stays on the timeline but is neither played nor rendered (a part that was
    /// rendered in place, or muted by hand).
    bool muted = false;
    /// Audio clips (Baccan Tune): the notes found in the source and the user's pitch / time edits,
    /// non-destructive. Null until the first edit. Immutable: an edit replaces the whole object (so
    /// copying the model is cheap and a renderer can compare pointers).
    std::shared_ptr<const tune::PitchEdit> pitch_edit;
    /// What the clip reads: the decoded source, or (a clip stretched by `playback_rate` with
    /// `preserve_pitch`) its time-stretched rendering.
    std::shared_ptr<const AudioClipBuffer> audio_buffer;
    /// The decoded source at its own speed, set with `audio_buffer` by `prepare_clip_audio`.
    std::shared_ptr<const AudioClipBuffer> unstretched_audio;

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

/// 0.2: a video file shown in the Video panel in sync with the Timeline, for scoring to picture.
/// The frame on screen at Timeline beat `b` (b >= start_beat) is the one at
/// `offset_seconds + seconds(start_beat .. b)` in the file, so the picture keeps real time across
/// tempo changes. Before `start_beat`, or past the end of the file, the panel shows black.
struct VideoModel {
    std::string path;            ///< the video file (absolute, or relative to the project folder)
    double start_beat = 0.0;     ///< where the video's first shown frame sits on the Timeline
    double offset_seconds = 0.0; ///< how far into the file playback starts (trims the head)
    float opacity = 1.0F;        ///< 0..1, dims the picture (0 hides it)

    bool operator==(const VideoModel&) const = default;
};

/// 0.2 Teleprompter: one line of the song's lyrics, shown while the playhead is inside
/// [start_beat, start_beat + length_beats). Lines live in `ProjectModel::lyrics`, sorted by start;
/// they may leave gaps (instrumental parts) and should not overlap (the later start wins).
struct LyricLineModel {
    std::uint32_t line_id = 0;
    double start_beat = 0.0;
    double length_beats = 4.0;
    std::string text;

    bool operator==(const LyricLineModel&) const = default;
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
    std::optional<VideoModel> video; ///< 0.2: the picture to score to (none by default)
    std::vector<LyricLineModel> lyrics; ///< 0.2 Teleprompter: sorted by start_beat (none by default)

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
    std::uint32_t next_lyric_id = 1;

    [[nodiscard]] MarkerModel* find_marker(std::uint32_t marker_id) noexcept;
    [[nodiscard]] const MarkerModel* find_marker(std::uint32_t marker_id) const noexcept;

    [[nodiscard]] LyricLineModel* find_lyric_line(std::uint32_t line_id) noexcept;
    [[nodiscard]] const LyricLineModel* find_lyric_line(std::uint32_t line_id) const noexcept;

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
