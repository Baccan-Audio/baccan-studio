#pragma once

#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace baccan::core {

/// A key that switches the articulation of a sampled instrument (Kontakt "keyswitch").
struct PresetKeySwitch {
    int note = 0; ///< MIDI note 0..127
    std::string name;
    bool operator==(const PresetKeySwitch&) const = default;
};

/// A MIDI controller the sound responds to (1 = mod wheel / dynamics, 11 = expression, ...).
struct PresetController {
    int cc = 0; ///< 0..127
    std::string name;
    bool operator==(const PresetController&) const = default;
};

/// What helps someone compose with a preset (all optional). Stored as `meta` in the preset file; older
/// files have none. Personal: it may name files on this computer (`source_file`), so preset files are
/// never shared (docs/INSTRUMENT_DEFINITIONS.md).
struct PresetMeta {
    std::string description;
    std::string category;     ///< e.g. "Strings", "Bass", "Pad"
    std::vector<std::string> tags;
    std::string instrument;   ///< e.g. "16 Violins"
    std::string articulation; ///< e.g. "Spiccato"
    std::string family;       ///< e.g. "Strings"
    std::string library;      ///< e.g. "Nucleus"
    std::string plugin_name;  ///< shown while the plugin is not installed
    int range_low = -1;       ///< lowest playable MIDI note, -1 unknown
    int range_high = -1;      ///< highest playable MIDI note, -1 unknown
    std::vector<PresetKeySwitch> keyswitches;
    std::vector<PresetController> controllers;
    std::string catalogue_entry; ///< instrument catalogue entry the preset was captured for
    std::string source_file;     ///< the file the plugin loaded to make this sound (checked for availability)

    [[nodiscard]] bool empty() const noexcept;
    bool operator==(const PresetMeta&) const = default;
};

/// `meta` as stored in a preset file and shown over MCP (empty fields left out).
[[nodiscard]] nlohmann::json preset_meta_to_json(const PresetMeta& meta);
/// Reads `meta`. Unknown keys, wrong types and out-of-range values are refused with a reason in `error`
/// (when `strict`); otherwise they are skipped (reading files written by other versions).
bool preset_meta_from_json(const nlohmann::json& in, PresetMeta& out, std::string* error, bool strict);

/// User presets (M22): any plugin, built-in or third-party, can save its current settings under a
/// name and load them later. Files live in `<data>/presets/<plugin id>/<name>.json`, where
/// `<data>` is `$BACCAN_DATA_DIR`, `$XDG_DATA_HOME/baccan-studio` or `~/.local/share/baccan-studio`.
struct UserPresetData {
    std::string name;
    std::string plugin_id;
    std::vector<std::pair<std::uint32_t, float>> params; ///< (parameter id, normalized value)
    std::string state_b64;                               ///< opaque plugin state (third-party)
    PresetMeta meta;                                     ///< optional
    /// 1 and 2 list every parameter (1 even the MIDI controller stand-ins); 3: beside a plugin state,
    /// only the parameters set from Baccan. `meta` is optional from 2 on.
    int format_version = kFormatVersion;
    static constexpr int kFormatVersion = 3;
    /// With a plugin state: whether `params` may be written after it (see `capture_user_preset`).
    [[nodiscard]] bool state_decides_params() const noexcept { return format_version >= 3; }
};

struct UserPresetInfo {
    std::string name;
    std::filesystem::path path;
};

[[nodiscard]] std::filesystem::path data_dir();
[[nodiscard]] std::filesystem::path user_preset_dir(const std::string& plugin_id);
[[nodiscard]] std::filesystem::path user_presets_root();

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

// ---- Preset library: every saved preset of every plugin, without loading plugin states ----------

/// One preset file as the library lists it. Reading it never decodes (nor even reads) the plugin state.
struct PresetLibraryEntry {
    std::string id; ///< "<plugin folder>/<file stem>": stable while the file keeps its name
    std::string name;
    std::string plugin_id;
    std::filesystem::path path;
    PresetMeta meta;
    std::size_t param_count = 0;
    std::uintmax_t file_bytes = 0;
    std::string error; ///< not empty: the file is not a readable preset (and says why)
};

/// Reads the name, plugin, parameter count and metadata of a preset file, stopping before the plugin
/// state (which may be hundreds of megabytes).
[[nodiscard]] PresetLibraryEntry read_preset_header(const std::filesystem::path& file);

/// Every preset file under `user_presets_root()`, sorted by plugin then name. Unchanged files are
/// answered from a cache keyed by path, size and modification time.
[[nodiscard]] std::vector<PresetLibraryEntry> scan_preset_library();

/// The file of a library id ("<plugin folder>/<file stem>"); empty if there is none. Ids that leave
/// the presets folder are refused.
[[nodiscard]] std::filesystem::path preset_file_for_id(const std::string& id);

/// Replaces the metadata of a preset file, keeping its parameters and plugin state.
bool update_user_preset_meta(const std::filesystem::path& file, const PresetMeta& meta,
                             std::string* error_out = nullptr);

} // namespace baccan::core
