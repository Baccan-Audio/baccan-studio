// Getting sound into Baccan Sampler and slicing it (docs/SAMPLER.md): the operations the editor, MCP
// and the CLI share. Every change goes through the CommandBus as one undo step. Main thread only.
#pragma once

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "core/sample_analysis.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace baccan::audio::sampler {

/// Quietest level the automatic trim keeps.
inline constexpr float kRecordTrimDb = -45.0F;
/// Longest recording the sampler takes.
inline constexpr double kMaxRecordSeconds = 600.0;

struct ImportOptions {
    bool auto_trim = false;   ///< cut the silence around the sound (start / end, the file is untouched)
    bool detect_root = true;  ///< set root key and tune from the pitch, when there is one
    float trim_db = -50.0F;
    core::SampleCredit credit{}; ///< who made the sound, kept with the zone (empty: unknown)
};

struct Result {
    bool ok = false;
    std::string error;
    std::string message;
    std::uint32_t track_id = 0;
    std::vector<std::uint32_t> zone_ids;
    std::optional<core::RootEstimate> root; ///< of the single sample loaded
    std::string file;                       ///< the audio file used or written
    std::uint32_t clip_id = 0;              ///< the MIDI clip written by a slice
    std::vector<std::string> unread;        ///< files of a multi-file load that could not be read
};

/// The sampler on `track_id`; null when there is none (or no such track).
[[nodiscard]] const core::DeviceInstanceModel* find_sampler(const core::ProjectModel& project,
                                                            std::uint32_t track_id) noexcept;

/// Applies trim and root detection to a loaded zone; returns the detected root, if any.
std::optional<core::RootEstimate> prepare_zone(core::SampleSlotModel& zone, const ImportOptions& options);

/// Classic mode: the sampler of `track_id` plays `file` across the whole keyboard (its other zones
/// are replaced). `track_id` 0: on a new sampler track. A track with another instrument is refused.
Result load_sample(core::CommandBus& bus, std::uint32_t track_id, const std::filesystem::path& file,
                   const ImportOptions& options = {});

/// Multisample: adds one zone per file (root from the pitch, else C4 upwards), keeping the existing
/// zones, then spreads the key ranges between the roots when `spread`.
Result add_samples(core::CommandBus& bus, std::uint32_t track_id, const std::vector<std::filesystem::path>& files,
                   const ImportOptions& options = {}, bool spread = true);

/// *Send to Sampler*: renders what an audio clip plays (trim, gain, fades, stretch, pitch edits) into
/// `directory` and loads it as in `load_sample`.
Result send_clip(core::CommandBus& bus, std::uint32_t clip_track_id, std::uint32_t clip_id,
                 std::uint32_t target_track_id, const std::filesystem::path& directory,
                 const ImportOptions& options = {});

/// Writes `buffer` into `directory` under `name` and loads it as in `load_sample`.
Result load_buffer(core::CommandBus& bus, std::uint32_t track_id, const core::AudioClipBuffer& buffer,
                   const std::string& name, const std::filesystem::path& directory, const ImportOptions& options);

struct SliceRequest {
    std::uint32_t zone_id = 0; ///< the zone whose region is cut (usually the Classic zone)
    core::SliceOptions slicing;
    core::SliceZoneOptions zones;
    bool write_midi = false;
    double at_beat = 0.0;    ///< where the MIDI clip starts
    double source_bpm = 0.0; ///< tempo of the audio for the clip; 0: `slicing.bpm`, else the project's
};

/// Slice mode: replaces the sampler's zones with the slices of one zone's region on consecutive keys,
/// optionally writing the MIDI clip that plays them back, in one undo step.
Result slice(core::CommandBus& bus, std::uint32_t track_id, const SliceRequest& request);

// ---- Recording on the fly ----------------------------------------------------------------------

enum class RecordSource : std::uint8_t {
    Input,  ///< a hardware input (microphone, instrument)
    Master, ///< the Master mix as it plays
};

/// Records into the sampler with the engine's capture, independently of the transport recording (the
/// two exclude each other).
class Recorder {
public:
    explicit Recorder(AudioEngine& engine) noexcept : engine_(engine) {}
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;
    ~Recorder() { cancel(); }

    /// False with `error` set when a recording is already running. `input`: first hardware input
    /// (0-based); mono unless `stereo`.
    bool start(RecordSource source, int input, bool stereo, std::string* error = nullptr);
    [[nodiscard]] bool recording() const noexcept { return recording_; }
    [[nodiscard]] RecordSource source() const noexcept { return source_; }
    [[nodiscard]] double seconds() const;
    [[nodiscard]] float live_peak() const noexcept { return engine_.capture_live_peak(); }

    /// Stops and loads the take into the sampler of `target_track_id` (0: a new track), saved as a WAV
    /// in `directory`, trimmed to the sound (`kRecordTrimDb`) with its root detected.
    Result stop(core::CommandBus& bus, std::uint32_t target_track_id, const std::filesystem::path& directory,
                bool auto_trim = true, bool detect_root = true);
    /// Stops and throws the take away.
    void cancel();

private:
    AudioEngine& engine_;
    bool recording_ = false;
    RecordSource source_ = RecordSource::Input;
    int input_ = 0;
    std::uint64_t started_ms_ = 0;
};

/// Resample: renders offline what `source_track_id` (0: the Master) plays between two beats and loads
/// it into the sampler of `target_track_id` (0: a new track). The target cannot be the source.
Result resample(core::CommandBus& bus, std::uint32_t source_track_id, double start_beat, double end_beat,
                std::uint32_t target_track_id, const std::filesystem::path& directory, std::uint32_t sample_rate,
                const ImportOptions& options = {.auto_trim = true, .detect_root = true, .trim_db = kRecordTrimDb});

} // namespace baccan::audio::sampler
