#include "core/app_settings.hpp"
#include "core/demo_projects.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>

using namespace baccan::core;

TEST_CASE("Welcome demo is Scrapyard Orbit and the test loop stays in the catalog", "[demo]") {
    CHECK(std::string(welcome_demo().id) == "scrapyard_orbit");
    bool has_loop = false;
    for (const DemoSong& d : demo_catalog()) {
        has_loop = has_loop || std::string(d.id) == "first_playable";
    }
    CHECK(has_loop);
}

TEST_CASE("Welcome demo is due on first start and on minor / major updates, not on patches", "[demo]") {
    CHECK(welcome_due("", 0, 4));      // first ever start
    CHECK_FALSE(welcome_due("0.4", 0, 4));
    CHECK_FALSE(welcome_due(welcome_stamp(0, 4), 0, 4)); // patch release: same stamp
    CHECK(welcome_due("0.4", 0, 5));   // minor update
    CHECK(welcome_due("0.9", 1, 0));   // major update
}

TEST_CASE("find_demo_file searches the given folders and skips built-in songs", "[demo]") {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "baccan_demo_find_test";
    fs::remove_all(dir);
    fs::create_directories(dir / "a");
    fs::create_directories(dir / "b");
    std::ofstream(dir / "b" / welcome_demo().file) << "x";

    const auto found = find_demo_file(welcome_demo(), {dir / "a", dir / "b"});
    REQUIRE(found.has_value());
    CHECK(found->filename() == welcome_demo().file);
    CHECK_FALSE(find_demo_file(welcome_demo(), {dir / "a"}).has_value());

    for (const DemoSong& d : demo_catalog()) {
        if (std::string(d.file).empty()) {
            CHECK_FALSE(find_demo_file(d, {dir / "b"}).has_value());
        }
    }
    fs::remove_all(dir);
}

TEST_CASE("welcome_shown_for survives the settings round trip", "[demo]") {
    AppSettings s;
    s.welcome_shown_for = "0.4";
    CHECK(settings_from_json(to_json(s)).welcome_shown_for == "0.4");
}

TEST_CASE("sample_save_dir survives the settings round trip", "[settings]") {
    AppSettings s;
    s.sample_save_dir = "/data/samples";
    CHECK(settings_from_json(to_json(s)).sample_save_dir == "/data/samples");
}

TEST_CASE("Every catalog file that is not built in exists in assets/demo", "[demo]") {
    namespace fs = std::filesystem;
    for (const DemoSong& d : demo_catalog()) {
        if (!std::string(d.file).empty()) {
            CHECK(fs::exists(fs::path(__FILE__).parent_path() / ".." / ".." / "assets" / "demo" / d.file));
        }
    }
}
