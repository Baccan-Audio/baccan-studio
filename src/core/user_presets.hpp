#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace baccan::core {

/// User presets (M22): any plugin, built-in or third-party, can save its current settings under a
/// name and load them later. Files live in `<data>/presets/<plugin id>/<name>.json`, where
/// `<data>` is `$BACCAN_DATA_DIR`, `$XDG_DATA_HOME/baccan-studio` or `~/.local/share/baccan-studio`.
struct UserPresetData {
    std::string name;
    std::string plugin_id;
    std::vector<std::pair<std::uint32_t, float>> params; ///< (parameter id, normalized value)
    std::string state_b64;                               ///< opaque plugin state (third-party)
};

struct UserPresetInfo {
    std::string name;
    std::filesystem::path path;
};

[[nodiscard]] std::filesystem::path data_dir();
[[nodiscard]] std::filesystem::path user_preset_dir(const std::string& plugin_id);

/// Presets saved for `plugin_id`, sorted by name (case-insensitive).
[[nodiscard]] std::vector<UserPresetInfo> list_user_presets(const std::string& plugin_id);

/// Writes (or overwrites) a preset atomically. Returns the file path, empty on failure.
std::filesystem::path save_user_preset(const UserPresetData& preset, std::string* error_out = nullptr);

/// Reads a preset file; false if it is not a Baccan preset.
bool load_user_preset(const std::filesystem::path& file, UserPresetData& out,
                      std::string* error_out = nullptr);

/// Finds a preset of `plugin_id` by name (case-insensitive, exact name or file stem).
[[nodiscard]] std::filesystem::path find_user_preset(const std::string& plugin_id,
                                                     const std::string& name);

bool delete_user_preset(const std::filesystem::path& file);

} // namespace baccan::core
