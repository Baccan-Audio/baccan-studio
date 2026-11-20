#pragma once

#include "core/project_model.hpp"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace baccan::core {

/// Template for File → New: empty song at 120 BPM with one Instrument track (Basic Synth).
[[nodiscard]] ProjectModel make_empty_project();

/// File extension of Baccan project files (JSON text inside; see docs/PROJECT_FORMAT.md).
inline constexpr const char* kProjectExtension = ".baccan";
/// Extension used before M21: still opened, never written by Save As.
inline constexpr const char* kLegacyProjectExtension = ".baccan.json";

/// True for a file saved by an older version (`*.baccan.json`).
[[nodiscard]] bool is_legacy_project_file(const std::filesystem::path& path);

/// Normalizes a chosen file name to `.baccan`: `song`, `song.json` and the legacy `song.baccan.json`
/// all become `song.baccan` (case-insensitive). Empty stays empty.
[[nodiscard]] std::filesystem::path with_project_extension(const std::filesystem::path& path);

/// Human-readable project name: file name without `.baccan` / `.baccan.json` / `.json`,
/// "Untitled" if empty.
[[nodiscard]] std::string project_display_name(const std::filesystem::path& path);

/// Moves `path` to the front of `recent` (removing duplicates) and truncates to `max_entries`.
void push_recent_project(std::vector<std::string>& recent, const std::filesystem::path& path,
                         std::size_t max_entries);

/// Drops entries that no longer exist on disk. Returns true if anything was removed.
bool prune_missing_recent_projects(std::vector<std::string>& recent);

// ---- Crash-recovery autosave (M20) ------------------------------------------------------------
// Each running instance writes `<config_dir>/autosave/autosave-<pid>.baccan.json` plus a small
// `autosave-<pid>.meta.json` sidecar while its project has unsaved changes. A clean exit removes
// both. Files left behind by a process that is no longer alive are offered for recovery.

struct AutosaveInfo {
    std::filesystem::path project_file;  ///< autosave-<pid>.baccan.json
    std::filesystem::path meta_file;     ///< autosave-<pid>.meta.json
    std::string original_path;           ///< project path at the time (empty = untitled)
    std::int64_t saved_at_unix = 0;      ///< seconds since the Unix epoch
    long pid = 0;
};

[[nodiscard]] std::filesystem::path autosave_dir(const std::filesystem::path& config_dir);

/// Writes the autosave pair atomically (project first, then the sidecar).
bool write_autosave(const std::filesystem::path& config_dir, long pid, const ProjectModel& project,
                    const std::filesystem::path& original_path, std::string* error_out = nullptr);

/// Removes the autosave pair of `pid` (no error if missing).
void remove_autosave(const std::filesystem::path& config_dir, long pid);

/// Lists autosaves whose owning process is gone (`pid_alive(pid) == false`), newest first.
[[nodiscard]] std::vector<AutosaveInfo>
find_recoverable_autosaves(const std::filesystem::path& config_dir,
                           const std::function<bool(long)>& pid_alive);

/// True if a process with this pid currently exists (POSIX `kill(pid, 0)`).
[[nodiscard]] bool process_is_alive(long pid);

} // namespace baccan::core
