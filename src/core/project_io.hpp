#pragma once

#include "core/project_model.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace baccan::core {

/// Serializes `ProjectModel` to a pretty-printed `.baccan.json` string (SPEC §12 PS-1..PS-4).
std::string project_to_json_string(const ProjectModel& project);

/// Deserializes `ProjectModel` from a `.baccan.json` string.
/// If `base_dir` is provided, relative audio clip WAV paths are resolved against `base_dir` and
/// preloaded into RAM (`AudioClipBuffer`).
std::optional<ProjectModel> project_from_json_string(std::string_view json_text,
                                                     const std::filesystem::path& base_dir = {},
                                                     std::string* error_out = nullptr);

/// Saves `project` atomically to `file_path` (`.baccan.json`).
bool save_project_file(const ProjectModel& project, const std::filesystem::path& file_path,
                       std::string* error_out = nullptr);

/// Loads a `.baccan.json` project from `file_path`, preloading any referenced WAV clips into RAM.
std::optional<ProjectModel> load_project_file(const std::filesystem::path& file_path,
                                              std::string* error_out = nullptr);

} // namespace baccan::core
