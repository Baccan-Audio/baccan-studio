#include "core/demo_projects.hpp"

#include <array>

namespace baccan::core {
namespace {

// Newest welcome song first. Never remove an entry: older demos stay in the menu.
constexpr std::array<DemoSong, 2> kCatalog{{
    {"scrapyard_orbit", "Scrapyard Orbit", "scrapyard_orbit.baccan",
     "Sci-fi big-beat piece made only with the built-in devices"},
    {"first_playable", "First Playable (test loop)", "",
     "Short loop used to test the program quickly"},
}};

} // namespace

std::span<const DemoSong> demo_catalog() { return kCatalog; }

const DemoSong& welcome_demo() { return kCatalog.front(); }

std::vector<std::filesystem::path> demo_search_dirs(const std::filesystem::path& exe_dir) {
    return {exe_dir / "../share/baccan-studio/demo", exe_dir / "../../assets/demo",
            exe_dir / "../../../assets/demo", exe_dir / "assets/demo"};
}

std::optional<std::filesystem::path> find_demo_file(const DemoSong& song,
                                                    const std::vector<std::filesystem::path>& search_dirs) {
    if (song.file == nullptr || song.file[0] == '\0') {
        return std::nullopt;
    }
    for (const std::filesystem::path& dir : search_dirs) {
        std::error_code ec;
        const std::filesystem::path candidate = dir / song.file;
        if (std::filesystem::is_regular_file(candidate, ec)) {
            return std::filesystem::weakly_canonical(candidate, ec);
        }
    }
    return std::nullopt;
}

std::string welcome_stamp(int major, int minor) {
    return std::to_string(major) + "." + std::to_string(minor);
}

bool welcome_due(const std::string& stored_stamp, int major, int minor) {
    return stored_stamp != welcome_stamp(major, minor);
}

} // namespace baccan::core
