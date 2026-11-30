#pragma once

#include "core/sound_catalog.hpp"

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

/// The instruments found in the user's sound folders: those of sound packs and SFZ programs
/// (docs/PLAYER.md). Not real-time safe.
namespace baccan::core {

struct LibraryItem {
    std::filesystem::path path; ///< pack folder or `.sfz` file
    std::string instrument_id;  ///< packs only
    std::string name;     ///< from the pack or the sound catalogue, else the SFZ file's name
    std::string library;  ///< the pack's name, or the SFZ library's folder
    std::string category; ///< as the pack or the catalogue says, else the folders between library and program
    std::string file_name; ///< SFZ only: the program's file name without extension
    bool sfz = false;
    bool catalogued = false; ///< named and categorised by the sound catalogue
    std::size_t zones = 0; ///< packs only
};

struct LibraryScan {
    std::vector<LibraryItem> items; ///< sorted by library, category, name
    /// Packs that were refused, with the reason.
    std::vector<std::pair<std::filesystem::path, std::string>> refused;
    bool truncated = false; ///< there was more than the limits allow
    std::size_t hidden = 0; ///< programs the sound catalogue leaves out (broken or redundant)
};

inline constexpr std::size_t kLibraryMaxItems = 5000;

/// Looks through `folders` (to a limited depth). Folders that hold SFZ fragments only (`modules`,
/// `mappings`, `includes`, `controls`, `maps`, `keymaps`) are passed over, as are hidden ones.
/// It reads every pack's manifest, which can take seconds: the player window runs it on a worker
/// thread. When `cancel` becomes true, it stops after the folder or pack it is reading
/// (`truncated` is then set).
[[nodiscard]] LibraryScan scan_sound_folders(const std::vector<std::filesystem::path>& folders,
                                             const std::atomic<bool>* cancel = nullptr,
                                             const SoundCatalog& catalog = SoundCatalog::builtin());

/// Where packs and libraries are looked for without being added: `<data>/packs` and the
/// `Libraries` folder beside the sample folder.
[[nodiscard]] std::vector<std::filesystem::path> default_sound_folders();

} // namespace baccan::core
