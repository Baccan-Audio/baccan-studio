#include "core/app_settings.hpp"
#include "core/preset_aliases.hpp"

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

TEST_CASE("M12 settings sections round-trip (audio, MIDI, plugins, MCP, UI, library)",
          "[settings][m12]") {
    AppSettings s;
    s.ui_scale = 1.25F;
    s.theme = "daylight";
    s.audio.backend = "alsa";
    s.audio.alsa_playback = "plughw:1,0";
    s.audio.alsa_capture = "plughw:1,0";
    s.audio.alsa_periods = 3;
    s.audio.requested_buffer_size = 256;
    s.audio.requested_sample_rate = 96000;
    s.audio.output_ports = {"system:playback_1", "system:playback_2"};
    s.audio.input_ports = {"", "system:capture_1", "", "system:capture_4"}; // positions kept
    s.audio.auto_connect_inputs = false;
    s.midi.connect_all_inputs = false;
    s.midi.enabled_inputs = {"a2j:KeyStep [24] (capture): KeyStep MIDI 1"};
    s.plugins.extra_paths = {"/opt/plugins/clap"};
    s.plugins.scan_out_of_process = false;
    s.plugins.scan_wine_prefixes = false;
    s.plugins.extra_wine_prefixes = {"/home/u/prefixes/music"};
    s.mcp.enabled = false;
    s.mcp.socket_path = "/tmp/baccan-test.sock";
    s.mcp.http_enabled = true;
    s.mcp.http_port = 9123;
    s.browser_dirs = {"/home/u/Samples"};
    s.flp_sample_dirs = {"/mnt/fl/Data/Patches"};

    const AppSettings back = baccan::core::settings_from_json(baccan::core::to_json(s));
    CHECK(back == s);
}

TEST_CASE("M12 settings sanitize out-of-range values", "[settings][m12]") {
    const AppSettings s = baccan::core::settings_from_json(R"({
        "ui_scale": 9.0,
        "theme": "neon",
        "audio": { "requested_buffer_size": 300, "requested_sample_rate": 5 },
        "mcp": { "http_port": 80, "socket_path": 12 },
        "plugins": { "extra_paths": ["", "/ok", 3] }
    })");
    CHECK(s.ui_scale == 2.5F);
    CHECK(s.theme == "graphite"); // unknown theme: the default
    CHECK(s.audio.requested_buffer_size == 512); // rounded up to a power of two
    CHECK(s.audio.requested_sample_rate == 0);
    CHECK(s.mcp.http_port == baccan::core::McpSettings{}.http_port);
    CHECK(s.mcp.socket_path.empty());
    CHECK(s.plugins.extra_paths == std::vector<std::string>{"/ok"});
    CHECK(baccan::core::settings_from_json(R"({"audio":{"requested_buffer_size":100000}})")
              .audio.requested_buffer_size == 4096);
}

TEST_CASE("M12 settings JSON merge-patch", "[settings][m12]") {
    AppSettings base;
    base.vsync = true;
    base.mcp.http_port = 9000;
    std::string err;
    const auto next = baccan::core::apply_settings_patch(
        base, R"({"vsync": false, "mcp": {"http_enabled": true}, "audio": {"requested_buffer_size": 128}})",
        &err);
    REQUIRE(next.has_value());
    CHECK_FALSE(next->vsync);
    CHECK(next->mcp.http_enabled);
    CHECK(next->mcp.http_port == 9000); // untouched keys survive
    CHECK(next->audio.requested_buffer_size == 128);
    CHECK_FALSE(baccan::core::apply_settings_patch(base, "[1,2]", &err).has_value());
    CHECK_FALSE(err.empty());
}

TEST_CASE("M13 renderer preference round-trips and invalid values fall back to auto",
          "[settings][m13]") {
    AppSettings s;
    CHECK(s.renderer == "auto");
    s.renderer = "vulkan";
    s.vulkan_gpu = "NVIDIA";
    CHECK(s.idle_power_saving); // M15 default
    s.idle_power_saving = false;
    const AppSettings back = baccan::core::settings_from_json(baccan::core::to_json(s));
    CHECK(back.renderer == "vulkan");
    CHECK(back.vulkan_gpu == "NVIDIA");
    CHECK_FALSE(back.idle_power_saving);
    CHECK(baccan::core::settings_from_json(R"({"renderer":"directx"})").renderer == "auto");
    CHECK(baccan::core::settings_from_json(R"({"renderer":"opengl"})").renderer == "opengl");
}

TEST_CASE("A renamed factory preset keeps its star and is found by its old name", "[settings][presets]") {
    CHECK(baccan::core::current_preset_name("baccan.compressor", "Brickwall Safety Limiter") == "Soft Safety Limiter");
    CHECK(baccan::core::current_preset_name("baccan.compressor", "brickwall safety limiter") == "Soft Safety Limiter");
    CHECK(baccan::core::current_preset_name("baccan.compressor", "NY Parallel Crush") == "NY Parallel Crush");
    CHECK(baccan::core::current_preset_name("baccan.limiter", "Brickwall Safety Limiter") == "Brickwall Safety Limiter");
    const AppSettings s = baccan::core::settings_from_json(R"({"favorite_presets": [
        "baccan.compressor/Brickwall Safety Limiter", "baccan.reverb/Plate", "baccan.compressor/Soft Safety Limiter"]})");
    REQUIRE(s.favorite_presets.size() == 2); // the old key and the new one are one favourite
    CHECK(s.favorite_presets[0] == "baccan.compressor/Soft Safety Limiter");
    CHECK(s.favorite_presets[1] == "baccan.reverb/Plate");
}
