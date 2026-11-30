#pragma once

#include "core/project_model.hpp"

#include <functional>
#include <memory>
#include <string>

/// Offline time-stretching for Audio Clips (M16).
///
/// A clip plays its source at `ClipModel::playback_rate` (source seconds per timeline second).
/// With `preserve_pitch` the playable buffer is rendered once with a WSOLA time-stretch (same
/// pitch, new duration); otherwise the engine reads the source at a variable speed (tape-style,
/// pitch follows the rate — also used to transpose one-shot samples).
namespace baccan::core {

/// WSOLA time-stretch: returns a buffer `1 / rate` times as long as `in` with the same pitch.
/// `rate` is clamped to [0.25, 4]. Non-RT (allocates).
std::shared_ptr<AudioClipBuffer> time_stretch(const AudioClipBuffer& in, double rate);

/// The same along a time warp (clips that follow the tempo, D-022): a buffer `output_seconds` long
/// that plays at output second `u` what `in` holds around second `source_at_output(u)` (increasing),
/// with the same pitch. Unlike `time_stretch` it keeps attacks (drum hits) whole and on time.
/// `keep_going`, when set, is polled with the progress (0..1); returning false abandons the work. Null when abandoned,
/// or when the result would be longer than kMaxStretchedSeconds. Non-RT (allocates).
/// The longest audio a tempo stretch makes: as long as the longest file that is decoded (AUDIT_2 M6:
/// a received project could ask for a hundred hours).
inline constexpr double kMaxStretchedSeconds = 2.0 * 3600.0;

std::shared_ptr<AudioClipBuffer> time_warp(const AudioClipBuffer& in, double output_seconds,
                                           const std::function<double(double)>& source_at_output,
                                           const std::function<bool(float)>& keep_going = {});

/// Returns the buffer a clip should play: the source itself, or a time-stretched rendering
/// (cached by `cache_key` + rate so clips sharing a sample share the memory). Non-RT.
std::shared_ptr<const AudioClipBuffer> playable_audio_buffer(
    const std::shared_ptr<const AudioClipBuffer>& source, const std::string& cache_key,
    double rate, bool preserve_pitch);

/// Sets `clip.audio_buffer` from `source` according to the clip's rate / pitch mode.
void prepare_clip_audio(ClipModel& clip, const std::shared_ptr<const AudioClipBuffer>& source);

/// Rate and offset the engine applies when reading `clip.audio_buffer`:
/// position(seconds) = (timeline_seconds_since_clip_start * read_rate) + offset_seconds_in_buffer.
struct ClipReadParams {
    double read_rate = 1.0;
    double offset_beats_in_buffer = 0.0;
};
[[nodiscard]] ClipReadParams clip_read_params(const ClipModel& clip) noexcept;

} // namespace baccan::core
