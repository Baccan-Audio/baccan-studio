#include "plugins/plugin_scanner.hpp"
#include "plugins/wine_plugins.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using namespace baccan::plugins::wine;

namespace {

void touch(const fs::path& p) {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << "x";
}

} // namespace

TEST_CASE("yabridgectl config.toml plugin_dirs are parsed", "[plugins][wine][m12]") {
    const auto dirs = parse_yabridge_plugin_dirs(R"(method = "copy"
plugin_dirs = [
    "/home/u/.wine/drive_c/Program Files/Common Files/VST3",
    '/home/u/.wine/drive_c/Program Files/VstPlugins',
    "/tmp/with \"quote\"",
]
vst2_location = "centralized"
)");
    REQUIRE(dirs.size() == 3U);
    CHECK(dirs[0] == "/home/u/.wine/drive_c/Program Files/Common Files/VST3");
    CHECK(dirs[1] == "/home/u/.wine/drive_c/Program Files/VstPlugins");
    CHECK(dirs[2] == "/tmp/with \"quote\"");
    CHECK(parse_yabridge_plugin_dirs("no dirs here").empty());
}

TEST_CASE("Windows plugins are detected in synthetic Wine prefixes", "[plugins][wine][m12]") {
    const fs::path home = fs::temp_directory_path() / "baccan_wine_test_home";
    fs::remove_all(home);
    const fs::path wine = home / ".wine";
    touch(wine / "drive_c/Program Files/Common Files/VST3/Serum.vst3/Contents/x86_64-win/Serum.vst3");
    touch(wine / "drive_c/Program Files/Common Files/VST3/Vital.vst3");
    touch(wine / "drive_c/Program Files/Common Files/CLAP/Surge XT.clap");
    touch(wine / "drive_c/Program Files/VstPlugins/OldSynth.dll");
    fs::create_directories(wine / "drive_c/Program Files (x86)/Common Files/VST3"); // empty
    const fs::path bottle = home / ".local/share/bottles/bottles/Music";
    touch(bottle / "drive_c/Program Files/Common Files/VST3/Kontakt.vst3");
    fs::create_directories(home / ".local/share/wineprefixes/not_a_prefix");

    const auto prefixes = detect_wine_prefixes(home, {});
    REQUIRE(prefixes.size() == 2U);

    YabridgeInfo yb;
    yb.yabridgectl = "/usr/bin/yabridgectl";
    yb.plugin_dirs = {wine / "drive_c/Program Files/Common Files"}; // parent of VST3 + CLAP
    const auto dirs = find_wine_plugin_dirs(prefixes, yb);
    REQUIRE(dirs.size() == 4U);
    std::size_t vst3_plugins = 0;
    for (const auto& d : dirs) {
        if (d.format == WineFormat::Vst3) {
            vst3_plugins += d.plugin_count;
        }
        if (d.prefix == wine && d.format != WineFormat::Vst2) {
            CHECK(d.bridged);
        }
        if (d.format == WineFormat::Vst2) {
            CHECK_FALSE(d.supported);
            CHECK(d.plugin_count == 1U);
        }
        if (d.prefix == bottle) {
            CHECK_FALSE(d.bridged);
        }
    }
    CHECK(vst3_plugins == 3U); // Serum bundle counted once, Vital, Kontakt

    const auto out = yabridge_output_dirs(home);
    REQUIRE(out.size() == 2U);
    CHECK(out[0] == home / ".vst3/yabridge");
    fs::remove_all(home);
}

TEST_CASE("run_command captures output and exit code without a shell", "[plugins][wine][m12]") {
    const auto ok = run_command({"sh", "-c", "echo hello; exit 3"});
    CHECK(ok.exit_code == 3);
    CHECK(ok.output.find("hello") != std::string::npos);
    const auto missing = run_command({"definitely-not-a-command-baccan"});
    CHECK(missing.exit_code == 127);
}

TEST_CASE("Plugin search paths append user folders without duplicates", "[plugins][m12]") {
    const auto defaults = baccan::plugins::PluginScanner::default_search_paths();
    REQUIRE_FALSE(defaults.empty());
    const auto paths = baccan::plugins::PluginScanner::search_paths(
        {defaults.front(), "/opt/custom/vst3", "/opt/custom/vst3/"});
    CHECK(paths.size() == defaults.size() + 1U);
}

TEST_CASE("Custom ~/.wine-* prefixes and prefix_of() are detected", "[plugins][wine][m12]") {
    const fs::path home = fs::temp_directory_path() / "baccan_wine_test_home2";
    fs::remove_all(home);
    touch(home / ".wine-refx/drive_c/Program Files/Common Files/VST3/Nexus.vst3/Contents/x86_64-win/Nexus.vst3");
    fs::create_directories(home / ".wine-empty"); // no drive_c → ignored
    const auto prefixes = detect_wine_prefixes(home, {});
    REQUIRE(prefixes.size() == 1U);
    CHECK(prefixes[0] == home / ".wine-refx");
    CHECK(prefix_of(home / ".wine-refx/drive_c/Program Files/Common Files/VST3") ==
          home / ".wine-refx");
    CHECK(prefix_of("/usr/lib/vst3").empty());
    fs::remove_all(home);
}
