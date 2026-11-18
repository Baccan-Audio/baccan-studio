#include "core/video_driver.hpp"

#include <catch2/catch_test_macros.hpp>

using baccan::core::choose_video_driver;
using baccan::core::parse_video_driver;
using baccan::core::VideoDriverPreference;

TEST_CASE("Video driver preference parsing", "[video]") {
    CHECK(parse_video_driver("x11", VideoDriverPreference::Auto) ==
          VideoDriverPreference::PreferX11);
    CHECK(parse_video_driver("auto", VideoDriverPreference::PreferX11) ==
          VideoDriverPreference::Auto);
    CHECK(parse_video_driver("wayland", VideoDriverPreference::Auto) ==
          VideoDriverPreference::Wayland);
    CHECK(parse_video_driver("bogus", VideoDriverPreference::Wayland) ==
          VideoDriverPreference::Wayland);
    CHECK(parse_video_driver("", VideoDriverPreference::Auto) == VideoDriverPreference::Auto);
    for (auto p : {VideoDriverPreference::PreferX11, VideoDriverPreference::Auto,
                   VideoDriverPreference::Wayland}) {
        CHECK(parse_video_driver(baccan::core::to_string(p), VideoDriverPreference::Auto) == p);
    }
}

TEST_CASE("X11 is forced on Wayland sessions by default (WN-1)", "[video]") {
    CHECK(choose_video_driver(VideoDriverPreference::PreferX11, "", true) == "x11");
}

TEST_CASE("No hint on plain X11 sessions", "[video]") {
    CHECK(choose_video_driver(VideoDriverPreference::PreferX11, "", false).empty());
    CHECK(choose_video_driver(VideoDriverPreference::Auto, "", false).empty());
}

TEST_CASE("Auto leaves SDL alone, Wayland forces native", "[video]") {
    CHECK(choose_video_driver(VideoDriverPreference::Auto, "", true).empty());
    CHECK(choose_video_driver(VideoDriverPreference::Wayland, "", true) == "wayland");
}

TEST_CASE("Environment override wins over the setting", "[video]") {
    CHECK(choose_video_driver(VideoDriverPreference::PreferX11, "auto", true).empty());
    CHECK(choose_video_driver(VideoDriverPreference::Auto, "x11", true) == "x11");
    CHECK(choose_video_driver(VideoDriverPreference::PreferX11, "wayland", true) == "wayland");
    // Unknown override falls back to the setting.
    CHECK(choose_video_driver(VideoDriverPreference::PreferX11, "nonsense", true) == "x11");
}
