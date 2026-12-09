#pragma once

#include "core/project_model.hpp"

#include <filesystem>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace baccan::core {

/// Value of the top-level `"format"` member of every Baccan project file (`.baccan`). Files written
/// before it existed (`.baccan.json`, no marker) are still accepted.
inline constexpr const char* kProjectFormatId = "baccan-project";

/// Maps an audio clip to the string stored as its `audio_path` (container saves store the name of
/// the embedded entry, "audio/NNN-name.ext", instead of the file path).
using AudioPathMapper = std::function<std::string(const ClipModel&)>;

/// Serializes `ProjectModel` to a pretty-printed `.baccan` string (SPEC §12 PS-1..PS-4).
std::string project_to_json_string(const ProjectModel& project, const AudioPathMapper& mapper = {});

/// Authorizes and resolves a serialized audio reference before any read, or throws with a reason.
using ProjectAudioResolver = std::function<std::filesystem::path(std::string_view)>;
struct ProjectAudioError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

/// Deserializes trusted `ProjectModel` JSON. For received files use `load_project_file` instead:
/// without a resolver, relative audio references are resolved against `base_dir` as before.
std::optional<ProjectModel> project_from_json_string(std::string_view json_text,
                                                     const std::filesystem::path& base_dir = {},
                                                     std::string* error_out = nullptr,
                                                     const ProjectAudioResolver& resolve_audio = {});

/// Saves `project` atomically. A `.baccan` file becomes a self-contained **container** (ZIP with
/// `project.json` and every audio source, D-014); any other name (`.baccan.json`, `.json`) gets
/// plain JSON text that references audio by path.
bool save_project_file(const ProjectModel& project, const std::filesystem::path& file_path,
                       std::string* error_out = nullptr);

/// Plain JSON text regardless of the extension (autosave, `--save-project=x.json`).
bool save_project_text_file(const ProjectModel& project, const std::filesystem::path& file_path,
                            std::string* error_out = nullptr);

/// Writes the container variant explicitly.
bool save_project_container(const ProjectModel& project, const std::filesystem::path& file_path,
                            std::string* error_out = nullptr);

/// Loads the container variant explicitly (`load_project_file` picks it automatically).
std::optional<ProjectModel> load_project_container(const std::filesystem::path& file_path,
                                                   std::string* error_out = nullptr);

/// Loads a project: the variant (container or text) is detected from the first bytes, so text
/// `.baccan` files and legacy `.baccan.json` files keep opening. Containers only resolve embedded
/// media. Text projects can reference local audio inside their project folder.
std::optional<ProjectModel> load_project_file(const std::filesystem::path& file_path,
                                              std::string* error_out = nullptr);

/// For an autosave selected from the application's private recovery directory only. Unlike
/// received text projects, autosaves can resolve the user's local recording and cache paths.
std::optional<ProjectModel> load_trusted_recovery_snapshot(const std::filesystem::path& file_path,
                                                           std::string* error_out = nullptr);

} // namespace baccan::core
