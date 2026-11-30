#pragma once

#include "core/project_model.hpp"

#include <filesystem>
#include <memory>

namespace baccan::core {

/// Sample clean-up (ROADMAP M29). Every function takes a buffer and returns a new
/// one with the same sample rate; none is real-time safe.

/// Samples quieter than this (linear peak of either channel) count as silence when trimming.
inline constexpr float kTrimThresholdDb = -60.0F;
/// Peak level `normalize_peak` aims for by default.
inline constexpr float kNormalizePeakDb = -1.0F;
/// Default fade lengths: short enough to keep a drum transient, long enough to avoid a click.
inline constexpr double kFadeInMs = 0.5;
inline constexpr double kFadeOutMs = 5.0;

/// Longest author / licence text and source text a credit keeps (bytes).
inline constexpr std::size_t kMaxCreditText = 200;
inline constexpr std::size_t kMaxCreditSource = 500;

/// Brings a credit into storable form: valid UTF-8, no control characters, trimmed and capped.
void sanitize_credit(SampleCredit& credit);

/// Subtracts each channel's mean.
[[nodiscard]] AudioClipBuffer remove_dc_offset(const AudioClipBuffer& in);

/// Drops the leading and trailing frames in which both channels stay below `threshold_db`. An
/// entirely silent buffer is returned unchanged (never an empty one).
[[nodiscard]] AudioClipBuffer trim_silence(const AudioClipBuffer& in,
                                           float threshold_db = kTrimThresholdDb);

/// Scales both channels by one gain so that the highest absolute sample is `peak_db` dBFS. Silence
/// is returned unchanged.
[[nodiscard]] AudioClipBuffer normalize_peak(const AudioClipBuffer& in,
                                             float peak_db = kNormalizePeakDb);

/// Linear fade-in from zero and fade-out to zero. Each fade is at most half the buffer.
[[nodiscard]] AudioClipBuffer apply_fades(const AudioClipBuffer& in, double fade_in_ms = kFadeInMs,
                                          double fade_out_ms = kFadeOutMs);

/// Applies the selected steps in the order DC, trim, normalise, fade. With nothing selected the
/// input itself is returned (no copy). Null in, null out.
[[nodiscard]] std::shared_ptr<const AudioClipBuffer>
process_sample(const std::shared_ptr<const AudioClipBuffer>& source,
               const SampleProcessing& processing);

/// Decodes `slot.audio_path` (relative paths resolve against `base_dir`) and fills `slot.source`
/// and `slot.buffer`. Non-finite samples are replaced by silence. Returns false, leaving both
/// null, when the file cannot be read or holds no audio.
bool load_sample_slot_audio(SampleSlotModel& slot, const std::filesystem::path& base_dir = {});

/// A ready-to-assign slot for `file`: absolute path, display name (the file name) and decoded,
/// processed audio. `missing()` is true when the file cannot be read.
[[nodiscard]] SampleSlotModel make_sample_slot(std::uint32_t slot, const std::filesystem::path& file,
                                               const SampleProcessing& processing = {});

} // namespace baccan::core
