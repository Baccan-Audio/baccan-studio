#pragma once

#include "core/video_driver.hpp"
#include "core/window_state.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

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

/// Audio backend preferences (JACK / PipeWire). 0 / empty = let the server decide.
struct AudioSettings {
    std::string backend = "auto";      ///< "auto" (JACK → ALSA), "jack", "alsa" (M18)
    std::string alsa_playback = "default";
    std::string alsa_capture;          ///< empty = no capture
    std::uint32_t alsa_periods = 2;
    std::uint32_t requested_buffer_size = 0; ///< frames (64..4096), 0 = server default
    std::uint32_t requested_sample_rate = 0; ///< Hz, 0 = server default
    /// Explicit playback ports for master L/R (empty = first physical playback ports).
    std::vector<std::string> output_ports;
    /// Explicit capture port per engine input in_1..in_8 (M17; entry i → input i+1, "" = none;
    /// empty list = physical capture ports in order).
    std::vector<std::string> input_ports;
    bool auto_connect_inputs = true;

    bool operator==(const AudioSettings&) const = default;
};

/// MIDI input preferences.
struct MidiSettings {
    bool connect_all_inputs = true;      ///< Connect every physical MIDI source
    std::vector<std::string> enabled_inputs; ///< Used when connect_all_inputs == false

    bool operator==(const MidiSettings&) const = default;
};

/// Plugin discovery preferences.
struct PluginSettings {
    std::vector<std::string> extra_paths; ///< Additional CLAP/VST3 folders
    bool scan_out_of_process = true;
    bool scan_wine_prefixes = true;       ///< Detect Windows plugins installed in Wine prefixes
    std::vector<std::string> extra_wine_prefixes;

    bool operator==(const PluginSettings&) const = default;
};

/// Embedded MCP server preferences (SPEC AI-2, AI-4).
struct McpSettings {
    bool enabled = true;
    std::string socket_path;  ///< empty = <config_dir>/mcp.sock
    bool http_enabled = false;
    std::uint16_t http_port = 8765; ///< bound on 127.0.0.1 only

    bool operator==(const McpSettings&) const = default;
};

/// Per-user application settings stored in `<config_dir>/settings.json`.
/// UI layout geometry for docked panels lives in ImGui's own `imgui.ini` next to it.
struct AppSettings {
    static constexpr int kFormatVersion = 1;

    VideoDriverPreference video_driver = VideoDriverPreference::PreferX11;
    bool vsync = true;
    float ui_scale = 0.0F; ///< 0 = follow the display content scale; otherwise 0.75..2.5
    /// Interface theme: "graphite" (dark, the default) or "daylight" (light). docs/UI_DESIGN.md
    std::string theme = "graphite";
    std::string renderer = "auto"; ///< "auto" (Vulkan, falls back to OpenGL), "vulkan", "opengl"
    std::string vulkan_gpu;        ///< Substring of the Vulkan device name; empty = automatic
    /// M15: throttle redraws when idle (30 fps) or in the background (10 fps).
    bool idle_power_saving = true;
    std::map<std::string, PanelState> panels;
    /// The main window as it was last seen (restored at the next start; written by the application).
    WindowSettings window;
    AudioSettings audio;
    MidiSettings midi;
    PluginSettings plugins;
    McpSettings mcp;
    /// Sample folders shown in the Browser (empty = defaults: assets, ~/Music, cwd).
    std::vector<std::string> browser_dirs;
    /// Folders the preset player searches for sound packs and SFZ libraries, besides the usual ones.
    std::vector<std::string> sound_dirs;
    /// Extra folders searched for samples when importing FL Studio projects.
    std::vector<std::string> flp_sample_dirs;
    /// M20: most recently used project files (newest first, at most `kMaxRecentProjects`).
    static constexpr std::size_t kMaxRecentProjects = 10;
    std::vector<std::string> recent_projects;
    /// M20: folder of the last project dialog / WAV export (start location of file dialogs).
    std::string last_project_dir;
    std::string last_export_dir;
    /// "major.minor" of the version that last showed the welcome demo song (empty = never).
    std::string welcome_shown_for;
    /// The one folder where Baccan Studio saves samples ("Save as sample"). Empty =
    /// `core::default_sample_dir()`. Always listed in the Browser.
    std::string sample_save_dir;
    /// Pitch editor: what is heard while a note is clicked or dragged ("voice", "tone", "off").
    std::string pitch_preview = "voice";
    /// M20: crash-recovery autosave (writes `<config_dir>/autosave/` while the project is modified).
    bool autosave_enabled = true;
    std::uint32_t autosave_interval_s = 120; ///< 15..3600

    /// Editor frame: presets marked with the star, as "<plugin id>/<preset name>" (shown first in the
    /// preset list, `plugin_list_presets` marks them).
    std::vector<std::string> favorite_presets;
    /// Editor frame: how far Randomise moves each parameter, 0.05..1 of its range.
    float randomize_amount = 0.35F;

    bool operator==(const AppSettings&) const = default;

    /// Returns the state for `panel_id`, inserting defaults if missing.
    PanelState& panel(const std::string& panel_id) { return panels[panel_id]; }
};

/// Clamps out-of-range values back into their valid domain (called after parsing).
void sanitize(AppSettings& settings);

/// Applies a JSON merge-patch (RFC 7386) to `base` and returns the validated result.
/// Returns std::nullopt (with `error_out`) if the patch is not a JSON object.
std::optional<AppSettings> apply_settings_patch(const AppSettings& base,
                                                std::string_view patch_json,
                                                std::string* error_out = nullptr);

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
