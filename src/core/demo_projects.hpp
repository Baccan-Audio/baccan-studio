#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace baccan::core {

/// A demo song that ships with Baccan Studio (File → Demo Songs).
struct DemoSong {
    const char* id;          ///< stable identifier
    const char* title;       ///< menu label
    const char* file;        ///< file name under `<data>/demo/`; empty = built into the program
    const char* description; ///< one line shown as a tooltip
};

/// All demo songs, in menu order. The first entry with a file is the *welcome* song. Songs are
/// only ever added: older demos stay available from the menu.
[[nodiscard]] std::span<const DemoSong> demo_catalog();

/// The song opened on the first start and after a minor / major update.
[[nodiscard]] const DemoSong& welcome_demo();

/// Folders searched for demo files, given the folder of the executable: the installed layout
/// (`../share/baccan-studio/demo`, also inside an AppImage) and the source tree.
[[nodiscard]] std::vector<std::filesystem::path> demo_search_dirs(const std::filesystem::path& exe_dir);

/// Resolves `song.file` in `search_dirs`; nullopt for built-in songs or when nothing is found.
[[nodiscard]] std::optional<std::filesystem::path>
find_demo_file(const DemoSong& song, const std::vector<std::filesystem::path>& search_dirs);

/// "major.minor": the version stamp stored once the welcome song has been shown.
[[nodiscard]] std::string welcome_stamp(int major, int minor);

/// True when the welcome song is due: nothing is stored yet (first start) or the stored stamp
/// differs from the running version's. A patch release keeps the stamp, so it does not trigger.
[[nodiscard]] bool welcome_due(const std::string& stored_stamp, int major, int minor);

} // namespace baccan::core
