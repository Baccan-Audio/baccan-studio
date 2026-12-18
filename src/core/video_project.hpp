#pragma once

#include "core/command_bus.hpp"

#include <filesystem>
#include <string>

namespace baccan::core {

/// The file a project's video path names: relative paths count from the project's folder.
[[nodiscard]] std::filesystem::path resolve_video_path(const ProjectModel& project, const std::string& path);

/// 0.2: puts the sound of the project's video on a new audio track, lined up with the picture
/// (the clip starts at the video's Timeline start and skips the same head of the file). Returns
/// the new track and clip, or zeros with `error` filled when there is no video, it has no sound,
/// or the track cannot be made. Decodes the whole sound: call it off the audio thread.
CommandBus::NewAudioTrackResult import_video_sound(CommandBus& bus, std::string* error = nullptr);

} // namespace baccan::core
