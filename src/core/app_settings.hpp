#pragma once

#include "core/video_driver.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>

namespace baccan::core {

/// Persisted state of a dockable/detachable panel (SPEC UI-2, PS-5).
struct PanelState {
    bool visible = true;
    bool detached = false;

    /// Last geometry used while detached, in absolute desktop coordinates.
    bool has_detached_geometry = false;
    float detached_x = 0.0F;
    float detached_y = 0.0F;
    float detached_w = 0.0F;
    float detached_h = 0.0F;

    /// ImGui dock node the panel was last docked into (0 = unknown). Used to re-attach.
    std::uint32_t last_dock_id = 0;

    bool operator==(const PanelState&) const = default;
};

/// Per-user application settings stored in `<config_dir>/settings.json`.
/// UI layout geometry for docked panels lives in ImGui's own `imgui.ini` next to it.
struct AppSettings {
    static constexpr int kFormatVersion = 1;

    VideoDriverPreference video_driver = VideoDriverPreference::PreferX11;
    bool vsync = true;
    std::map<std::string, PanelState> panels;

    bool operator==(const AppSettings&) const = default;

    /// Returns the state for `panel_id`, inserting defaults if missing.
    PanelState& panel(const std::string& panel_id) { return panels[panel_id]; }
};

/// Serializes settings to a JSON string.
std::string to_json(const AppSettings& settings);

/// Parses settings from JSON. Missing or invalid fields keep their defaults; malformed
/// documents yield default settings. Never throws.
AppSettings settings_from_json(std::string_view json);

/// Loads settings from `file`; returns defaults if the file is missing or unreadable.
AppSettings load_settings(const std::filesystem::path& file);

/// Writes settings atomically (temp file + rename). Returns false on failure.
bool save_settings(const AppSettings& settings, const std::filesystem::path& file);

} // namespace baccan::core
