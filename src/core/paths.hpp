#pragma once

#include <filesystem>

namespace baccan::core {

/// Per-user configuration directory: `$XDG_CONFIG_HOME/baccan-studio` or
/// `~/.config/baccan-studio`. The directory is not created by this function.
std::filesystem::path config_dir();

/// Ensures `dir` exists. Returns false if it cannot be created.
bool ensure_dir(const std::filesystem::path& dir);

} // namespace baccan::core
