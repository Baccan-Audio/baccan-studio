#pragma once

#include "core/project_model.hpp"

#include <filesystem>
#include <memory>
#include <string>

namespace baccan::core {

/// Default folder for samples saved from Baccan Studio: `<music folder>/Baccan Studio/Samples`
/// (the XDG music folder, else `~/Music`).
[[nodiscard]] std::filesystem::path default_sample_dir();

/// The user's save folder (`AppSettings::sample_save_dir`) or the default when empty.
[[nodiscard]] std::filesystem::path effective_sample_dir(const std::string& configured);

/// Renders what an audio clip plays on its own: the trimmed region read at the clip's rate, with
/// its gain and fades, at the source sample rate (no track effects). Null for MIDI clips, clips
/// without audio, empty ranges, and clips whose sound still has to be rendered: unrendered pitch
/// edits and clips that follow the tempo (pass `audio::tuned_clip` for those). Not real-time safe.
[[nodiscard]] std::shared_ptr<AudioClipBuffer> render_clip_sample(const ClipModel& clip,
                                                                  const TransportModel& transport);

/// Writes `buffer` as a 32-bit float WAV into `dir` (created on demand). The file is named after
/// `name` (unsafe characters replaced) and never overwrites: " 2", " 3"... are appended.
/// Returns the path, or an empty path with `error_out` set.
std::filesystem::path save_sample(const AudioClipBuffer& buffer, const std::filesystem::path& dir,
                                  const std::string& name, std::string* error_out = nullptr);

} // namespace baccan::core
