#include "core/app_settings.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>

using baccan::core::AppSettings;
using baccan::core::PanelState;
using baccan::core::VideoDriverPreference;

TEST_CASE("Default settings prefer X11 and vsync", "[settings]") {
    const AppSettings s;
    CHECK(s.video_driver == VideoDriverPreference::PreferX11);
    CHECK(s.vsync);
    CHECK(s.panels.empty());
}

TEST_CASE("Settings JSON round-trip is lossless", "[settings]") {
    AppSettings s;
    s.video_driver = VideoDriverPreference::Auto;
    s.vsync = false;
    PanelState& mixer = s.panel("mixer");
    mixer.detached = true;
    mixer.has_detached_geometry = true;
    mixer.detached_x = 2100.0F;
    mixer.detached_y = 120.5F;
    mixer.detached_w = 900.0F;
    mixer.detached_h = 420.0F;
    mixer.last_dock_id = 0xDEADBEEF;
    PanelState& transport = s.panel("transport");
    transport.visible = false;

    const AppSettings back = baccan::core::settings_from_json(baccan::core::to_json(s));
    CHECK(back == s);
}

TEST_CASE("Malformed JSON yields defaults without throwing", "[settings]") {
    CHECK(baccan::core::settings_from_json("{not json") == AppSettings{});
    CHECK(baccan::core::settings_from_json("[]") == AppSettings{});
    CHECK(baccan::core::settings_from_json("") == AppSettings{});
}

TEST_CASE("Wrongly typed fields keep their defaults", "[settings]") {
    const AppSettings s = baccan::core::settings_from_json(R"({
        "video_driver": 42,
        "vsync": "yes",
        "panels": { "mixer": { "detached": "true", "visible": false,
                               "detached_geometry": { "x": 1, "y": 2, "w": 0, "h": 10 } } }
    })");
    CHECK(s.video_driver == VideoDriverPreference::PreferX11);
    CHECK(s.vsync);
    REQUIRE(s.panels.count("mixer") == 1);
    CHECK_FALSE(s.panels.at("mixer").detached);
    CHECK_FALSE(s.panels.at("mixer").visible);
    CHECK_FALSE(s.panels.at("mixer").has_detached_geometry); // zero width is invalid
}

TEST_CASE("Settings save and load through the filesystem", "[settings]") {
    const auto dir = std::filesystem::temp_directory_path() / "baccan_settings_test";
    std::filesystem::create_directories(dir);
    const auto file = dir / "settings.json";

    AppSettings s;
    s.panel("timeline").detached = true;
    REQUIRE(baccan::core::save_settings(s, file));
    CHECK(baccan::core::load_settings(file) == s);
    CHECK_FALSE(std::filesystem::exists(dir / "settings.json.tmp"));

    std::filesystem::remove_all(dir);
    CHECK(baccan::core::load_settings(file) == AppSettings{});
}
