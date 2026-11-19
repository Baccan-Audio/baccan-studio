#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

/// Detection of Windows plugins installed inside Wine prefixes and of the yabridge bridge
/// (Settings → Plugins → Windows plugins). Windows `.vst3` / `.clap` binaries cannot be loaded
/// directly: yabridge (`yabridgectl add <dir>` + `yabridgectl sync`) creates Linux bridge
/// plugins in `~/.vst3/yabridge` and `~/.clap/yabridge`, which the regular scan picks up.
namespace baccan::plugins::wine {

enum class WineFormat : unsigned char { Vst3, Clap, Vst2 };

[[nodiscard]] const char* wine_format_label(WineFormat f) noexcept;

struct WinePluginDir {
    std::filesystem::path prefix;  ///< Wine prefix root (contains drive_c)
    std::filesystem::path dir;     ///< Plugin folder inside drive_c
    WineFormat format = WineFormat::Vst3;
    std::size_t plugin_count = 0;
    std::vector<std::string> plugin_names; ///< First few plugin names (display)
    bool bridged = false;  ///< Folder (or a parent) is registered in yabridgectl
    bool supported = true; ///< VST2 cannot be hosted by Baccan
};

struct YabridgeInfo {
    std::filesystem::path yabridgectl;  ///< Empty when not installed
    std::filesystem::path config_path;  ///< ~/.config/yabridgectl/config.toml
    std::vector<std::filesystem::path> plugin_dirs; ///< Folders registered in yabridgectl
    [[nodiscard]] bool installed() const noexcept { return !yabridgectl.empty(); }
};

/// Finds Wine prefixes: $WINEPREFIX, ~/.wine, ~/.wine-* / ~/.wine_*, ~/.local/share/wineprefixes/*, Bottles,
/// Lutris (~/Games/*), PlayOnLinux, plus `extra_prefixes`. Only folders with `drive_c` count.
[[nodiscard]] std::vector<std::filesystem::path> detect_wine_prefixes(
    const std::filesystem::path& home, const std::vector<std::filesystem::path>& extra_prefixes);

/// Returns the Wine prefix containing `path` (the ancestor that has a `drive_c` child), or empty.
[[nodiscard]] std::filesystem::path prefix_of(const std::filesystem::path& path);

/// Lists the VST3 / CLAP / VST2 plugin folders (non-empty) inside the given prefixes.
[[nodiscard]] std::vector<WinePluginDir> find_wine_plugin_dirs(
    const std::vector<std::filesystem::path>& prefixes, const YabridgeInfo& yabridge);

/// Locates `yabridgectl` (PATH, ~/.local/share/yabridge) and parses its config.
[[nodiscard]] YabridgeInfo detect_yabridge(const std::filesystem::path& home);

/// Parses the `plugin_dirs = [ "...", ... ]` array of a yabridgectl `config.toml`.
[[nodiscard]] std::vector<std::filesystem::path> parse_yabridge_plugin_dirs(
    const std::string& toml_text);

/// Folders where yabridge writes the bridged Linux plugins (scanned automatically).
[[nodiscard]] std::vector<std::filesystem::path> yabridge_output_dirs(
    const std::filesystem::path& home);

struct CommandResult {
    int exit_code = -1;
    std::string output; ///< stdout + stderr
};

/// Runs `argv` without a shell (blocking), capturing its output. Use from a worker thread.
CommandResult run_command(const std::vector<std::string>& argv);

/// `yabridgectl add <dir>` (skipped when already registered) followed by `yabridgectl sync`.
CommandResult yabridge_add_and_sync(const YabridgeInfo& yabridge,
                                    const std::vector<std::filesystem::path>& dirs);

} // namespace baccan::plugins::wine
