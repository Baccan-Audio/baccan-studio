#pragma once

#include "core/flp_reader.hpp"
#include "core/project_model.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace baccan::core {

/// Options for converting an FL Studio project into a Baccan project.
struct FlpImportOptions {
    /// Extra folders searched (recursively) for samples referenced by the FLP. The folder
    /// containing the `.flp` file is always searched first.
    std::vector<std::filesystem::path> sample_search_dirs;
    /// Maximum directory entries visited while indexing sample folders (keeps huge libraries
    /// from stalling the import).
    std::size_t max_indexed_files = 200000;
};

/// Human-readable summary of what was converted and what had to be approximated or skipped.
struct FlpImportReport {
    std::string fl_version;
    double bpm = 0.0;
    std::size_t channels_total = 0;
    std::size_t instrument_tracks = 0;
    std::size_t audio_tracks = 0;
    std::size_t midi_clips = 0;
    std::size_t audio_clips = 0;
    std::size_t notes = 0;
    std::vector<std::string> mappings; ///< e.g. "Nexus Bass (Fruity Wrapper) → baccan.synth / Reese Sub Bass"
    std::vector<std::string> warnings; ///< Skipped / approximated items
    std::vector<std::string> missing_samples;
};

/// Converts a parsed FLP into a fresh `ProjectModel` (one Baccan track per used FL channel).
/// `flp_path` is used to resolve relative sample paths and as the first sample search folder.
ProjectModel convert_flp_project(const flp::Project& flp, const std::filesystem::path& flp_path,
                                 const FlpImportOptions& options, FlpImportReport* report);

/// Reads `flp_path` and converts it. Returns std::nullopt (with `error_out`) if the file
/// cannot be parsed.
std::optional<ProjectModel> import_flp_file(const std::filesystem::path& flp_path,
                                            const FlpImportOptions& options,
                                            FlpImportReport* report = nullptr,
                                            std::string* error_out = nullptr);

/// Formats `report` as multi-line text (UI popup, CLI, MCP).
std::string format_flp_import_report(const FlpImportReport& report);

} // namespace baccan::core
