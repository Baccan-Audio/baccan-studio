#pragma once

#include "core/command_bus.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace baccan::core {

/// The signal a mono conversion keeps.
enum class MonoSource : std::uint8_t { Mix, Left, Right };

/// True when both channels hold the same samples (a mono input or file).
[[nodiscard]] bool is_dual_mono(const AudioClipBuffer& buffer) noexcept;

/// The clip's audio at its own speed: the model's buffer, or, when that holds a time-stretched
/// rendering, the unstretched audio the clip keeps (failing that, the file again; `base_dir`
/// resolves a relative path). Null when it cannot be read.
[[nodiscard]] std::shared_ptr<const AudioClipBuffer>
clip_source_audio(const ClipModel& clip, const std::filesystem::path& base_dir = {});

/// A copy of `in` with the chosen signal on both channels; Mix is (L + R) / 2. Not real-time safe.
[[nodiscard]] AudioClipBuffer to_mono(const AudioClipBuffer& in, MonoSource source);

struct MonoConversionResult {
    int converted = 0; ///< clips now playing a mono file
    std::string error; ///< why nothing changed (empty on success)
};

/// "Convert to mono": writes a new mono WAV into `directory` for every different source file and
/// points the clips at it, in one undo step. The original files are not touched. Clips that are not
/// audio, sit on a frozen track or are already mono are left alone.
MonoConversionResult convert_clips_to_mono(CommandBus& bus, const std::vector<CommandBus::ClipRef>& clips,
                                           MonoSource source, const std::filesystem::path& directory);

} // namespace baccan::core
