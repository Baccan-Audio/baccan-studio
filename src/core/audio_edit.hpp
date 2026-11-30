// The Audio Editor's operations on audio clips (trim, split, cut, level, loudness...).
//
// Positions are frames of the clip's audio at its own speed, counted from the first frame the clip
// plays. Nothing here changes a file on disk: operations that change samples write a new WAV and
// point the one edited clip at it, as one undo step. See docs/AUDIO_EDITOR.md.
#pragma once

#include "core/clip_channels.hpp"
#include "core/command_bus.hpp"
#include "core/project_model.hpp"
#include "core/tempo_map.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace baccan::core {

/// A half-open range of frames [begin, end).
struct FrameRange {
    std::size_t begin = 0;
    std::size_t end = 0;
    [[nodiscard]] std::size_t length() const noexcept { return end > begin ? end - begin : 0; }
    [[nodiscard]] bool empty() const noexcept { return end <= begin; }
    bool operator==(const FrameRange&) const = default;
};

enum class AudioEditOp : std::uint8_t {
    Trim,      ///< keep only the selection (the file is not touched)
    Split,     ///< two clips at the cursor (the file is not touched)
    ToNewClip, ///< the selection becomes a clip of its own (the file is not touched)
    Copy,
    Cut,
    Delete, ///< removes the selection; what follows moves up
    Paste,  ///< inserts at the cursor, or replaces the selection
    Silence,
    FadeIn,
    FadeOut,
    Gain,
    NormalizePeak,
    NormalizeLoudness,
    RemoveDc,
    Reverse,
    Mono,      ///< the whole clip
    BakePitch, ///< prints the clip's pitch edits into its audio and removes them
};
inline constexpr std::size_t kAudioEditOpCount = 17;

[[nodiscard]] const char* audio_edit_op_slug(AudioEditOp op) noexcept;  ///< "normalize_peak"
[[nodiscard]] const char* audio_edit_op_label(AudioEditOp op) noexcept; ///< "Normalize Peak"
[[nodiscard]] std::optional<AudioEditOp> parse_audio_edit_op(std::string_view slug) noexcept;
/// Trim, split and "to new clip": only clip positions change, so they are instant.
[[nodiscard]] bool is_audio_geometry_op(AudioEditOp op) noexcept;
/// Operations that move audio in time (cut, delete, paste, reverse): refused while the clip has
/// pitch edits, whose notes are anchored to the audio.
[[nodiscard]] bool audio_edit_moves_audio(AudioEditOp op) noexcept;
/// Operations that need a selection (they would be meaningless or destructive on the whole clip).
[[nodiscard]] bool audio_edit_needs_selection(AudioEditOp op) noexcept;

struct AudioEditParams {
    double gain_db = 0.0; ///< Gain
    double peak_db = -1.0; ///< NormalizePeak: the new highest sample
    double lufs = -14.0;  ///< NormalizeLoudness: the new integrated loudness
    /// NormalizeLoudness: the gain is reduced so that the true peak stays at or below this (nullopt:
    /// apply the target whatever the peaks do).
    std::optional<double> ceiling_db = -1.0;
    MonoSource mono = MonoSource::Mix;
    bool operator==(const AudioEditParams&) const = default;
};

// ---- Where a clip's audio is -------------------------------------------------------------------

/// The part of its source (at the source's own speed) an audio clip plays.
struct ClipAudioRegion {
    std::size_t first = 0; ///< first source frame the clip plays
    std::size_t end = 0;   ///< one past the last (never past the end of the source)
    std::uint32_t sample_rate = 48000;
    double rate = 1.0; ///< source seconds per timeline second (not 1: stretched or varispeed)
    [[nodiscard]] std::size_t length() const noexcept { return end > first ? end - first : 0; }
};

/// `source_frames` is the length of the unstretched source; 0 estimates it from the clip's buffer.
[[nodiscard]] ClipAudioRegion clip_audio_region(const ClipModel& clip, const TempoMap& tempo,
                                                std::size_t source_frames = 0);
/// The timeline beat at which the clip plays source frame `frame`.
[[nodiscard]] double clip_beat_at_frame(const ClipModel& clip, const TempoMap& tempo, std::size_t frame);
/// `clip` narrowed to `selection` (from the first frame it plays), with the audio staying where it
/// is on the timeline, as two cuts of `CommandBus::split_clip` would leave the part between them: a
/// fade is kept only on an edge that does not move.
[[nodiscard]] ClipModel clip_narrowed_to(const ClipModel& clip, const TransportModel& transport,
                                         FrameRange selection);

// ---- Signal operations (not real-time safe) ------------------------------------------------------

void audio_gain(AudioClipBuffer& buffer, FrameRange range, double gain_db) noexcept;
void audio_silence(AudioClipBuffer& buffer, FrameRange range) noexcept;
/// Linear fade over the range: from silence to full level (`fade_in`), or the reverse.
void audio_fade(AudioClipBuffer& buffer, FrameRange range, bool fade_in) noexcept;
void audio_reverse(AudioClipBuffer& buffer, FrameRange range) noexcept;
/// Subtracts from each channel its mean over the range.
void audio_remove_dc(AudioClipBuffer& buffer, FrameRange range);
/// Highest absolute sample of both channels in the range (linear).
[[nodiscard]] float audio_peak(const AudioClipBuffer& buffer, FrameRange range) noexcept;
[[nodiscard]] AudioClipBuffer audio_slice(const AudioClipBuffer& in, FrameRange range);
/// `in` with `range` replaced by `insert` (null: removed; an empty range inserts at `range.begin`).
[[nodiscard]] AudioClipBuffer audio_splice(const AudioClipBuffer& in, FrameRange range,
                                           const AudioClipBuffer* insert);
/// Cubic (Catmull-Rom) resampling, for pasting audio of another sample rate.
[[nodiscard]] AudioClipBuffer audio_resample(const AudioClipBuffer& in, std::uint32_t sample_rate);
/// The frame nearest `frame`, at most `max_distance` away, where the sum of both channels crosses
/// zero; `frame` itself when there is none. 0 and the length of the buffer stay as they are.
[[nodiscard]] std::size_t nearest_zero_crossing(const AudioClipBuffer& buffer, std::size_t frame,
                                                std::size_t max_distance) noexcept;

struct AudioStats {
    std::size_t frames = 0;
    double peak_db = -144.0;       ///< highest sample, dBFS (-144 for silence)
    double true_peak_db = -144.0;  ///< 4x oversampled, dBTP
    double rms_db = -144.0;        ///< over both channels
    std::optional<double> lufs;    ///< integrated; none below 400 ms or when nothing passes the gate
    double dc_offset = 0.0;        ///< largest absolute channel mean (linear)
};
/// Peak, RMS and loudness of a range. `cancel` makes it return early (the result is then partial).
[[nodiscard]] AudioStats measure_audio(const AudioClipBuffer& buffer, FrameRange range,
                                       const std::atomic<bool>* cancel = nullptr);

/// Minimum / maximum overview of a buffer at several resolutions, for drawing any zoom level.
class WaveformPeaks {
public:
    explicit WaveformPeaks(std::shared_ptr<const AudioClipBuffer> buffer);
    [[nodiscard]] const std::shared_ptr<const AudioClipBuffer>& buffer() const noexcept { return buffer_; }
    /// {lowest, highest} sample of channel 0 (left) or 1 (right) in frames [from, to).
    [[nodiscard]] std::pair<float, float> range(int channel, std::size_t from, std::size_t to) const noexcept;
    [[nodiscard]] float highest() const noexcept { return highest_; } ///< largest absolute sample
    [[nodiscard]] bool dual_mono() const noexcept { return dual_mono_; }

private:
    static constexpr std::size_t kFine = 64;
    static constexpr std::size_t kCoarse = 4096;
    struct MinMax {
        float lo = 0.0F;
        float hi = 0.0F;
    };
    std::shared_ptr<const AudioClipBuffer> buffer_;
    std::array<std::vector<MinMax>, 2> fine_;
    std::array<std::vector<MinMax>, 2> coarse_;
    float highest_ = 0.0F;
    bool dual_mono_ = true;
};

// ---- Editing a clip ------------------------------------------------------------------------------

/// Audio kept on each side of the clip in a new file, so that its edges can still be dragged out.
inline constexpr double kAudioEditHandleSeconds = 5.0;

/// Renders the pitch edit of `clip` into `source` (the clip's audio at its own speed); null on
/// failure. Supplied by the audio library, which owns the pitch renderer.
using PitchBaker = std::function<std::shared_ptr<const AudioClipBuffer>(
    const ClipModel& clip, const std::shared_ptr<const AudioClipBuffer>& source, const TempoMap& tempo)>;

/// Everything an edit needs, copied from the project, so it can be computed on another thread.
struct AudioEditJob {
    std::uint32_t track_id = 0;
    std::uint32_t clip_id = 0;
    /// Set to edit the sample of a Baccan Sampler zone instead of a clip (`clip_id` is then 0).
    std::optional<std::uint32_t> zone_id;
    AudioEditOp op = AudioEditOp::Gain;
    FrameRange selection; ///< from the first frame the clip plays; empty: cursor at `begin`
    AudioEditParams params;
    ClipModel clip;                     ///< as it was when the edit was asked for
    TransportModel transport;           ///< its tempo
    std::filesystem::path source_dir;   ///< resolves relative audio paths
    std::filesystem::path output_dir;   ///< where new audio files are written
    std::shared_ptr<const AudioClipBuffer> paste; ///< Paste: the clipboard
    PitchBaker bake;                    ///< BakePitch
};

/// A sampler zone seen as an audio clip, so that the editor and its operations work on a zone's
/// sample: the whole file at its own speed from beat 0, with the zone's gain. Positions are frames of
/// the file. Nullopt when there is no such zone or its audio is missing.
[[nodiscard]] std::optional<ClipModel> zone_edit_clip(const ProjectModel& project, std::uint32_t track_id,
                                                      std::uint32_t zone_id);
/// The transport the clip of `zone_edit_clip` is timed with.
[[nodiscard]] TransportModel zone_edit_transport();

/// Takes the clip from the project and says why the edit cannot be done (empty: it can). Fills
/// `job.clip`, `job.transport` and `job.source_dir`. Main thread; cheap.
[[nodiscard]] std::string prepare_audio_edit(const ProjectModel& project, AudioEditJob& job);

struct AudioEditOutput {
    std::string error;   ///< non-empty: nothing to apply
    std::string message; ///< what was done, for the user
    bool changes_clip = false; ///< false for Copy
    std::shared_ptr<const AudioClipBuffer> source;   ///< the new audio at its own speed
    std::shared_ptr<const AudioClipBuffer> playable; ///< as the clip will play it (stretched clips)
    std::string path;                  ///< the new file (empty: none was written)
    std::size_t first = 0;             ///< first frame of `source` the clip will play
    std::size_t old_first = 0;         ///< the frame of the old audio it was
    long long delta_frames = 0;        ///< change of the audio's length (cut, delete, paste)
    std::shared_ptr<const tune::PitchEdit> pitch_edit; ///< for the new audio
    SourceTempo source_tempo; ///< of the new audio, counted from its first sample (D-022)
    FrameRange selection;              ///< what to select afterwards, from the new first frame
    std::shared_ptr<const AudioClipBuffer> copied; ///< Cut / Copy: the new clipboard
};

/// Computes an edit that changes samples and writes the new file (not for geometry operations).
/// Heavy: call it off the UI thread. Changes nothing in the project.
[[nodiscard]] AudioEditOutput render_audio_edit(const AudioEditJob& job);

/// Applies a computed edit as one undo step. Refuses (deleting the new file) when the clip changed
/// since `prepare_audio_edit`, or became frozen. Main thread.
[[nodiscard]] bool commit_audio_edit(CommandBus& bus, const AudioEditJob& job, const AudioEditOutput& output,
                                     std::string* error_out = nullptr);

struct AudioGeometryResult {
    std::string error;
    std::uint32_t clip_id = 0; ///< the clip to show: the trimmed one, the new right half or the selection
    FrameRange selection;      ///< from that clip's first frame
};
/// Trim, split and "to new clip" (`job` prepared): one undo step. Main thread.
[[nodiscard]] AudioGeometryResult apply_audio_geometry(CommandBus& bus, const AudioEditJob& job);

} // namespace baccan::core
