#include "audio/audio_graph.hpp"
#include "core/project_model.hpp"
#include "plugins/plugin_scanner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <string>
#include <thread>

namespace {

std::filesystem::path plugins_dir() {
#if defined(BACCAN_TEST_PLUGINS_DIR)
    return {BACCAN_TEST_PLUGINS_DIR};
#else
    return std::filesystem::current_path() / "test_plugins";
#endif
}

std::string find_test_vst3_id() {
    auto& scanner = baccan::plugins::PluginScanner::global();
    for (int attempt = 0; attempt < 2; ++attempt) {
        for (const auto& d : scanner.descriptors()) {
            if (d.name == "Baccan Native VST3 Synth" &&
                d.status == baccan::plugins::ScanStatus::Ok) {
                return d.id;
            }
        }
        (void)scanner.scan_directories({plugins_dir() / "test_vst3.vst3"},
                                       /*out_of_process=*/false);
    }
    return {};
}

baccan::core::ProjectModel project_with_instrument(const std::string& plugin_id) {
    baccan::core::ProjectModel p;
    baccan::core::TrackModel t;
    t.track_id = 1;
    t.kind = baccan::core::TrackCategory::Instrument;
    t.name = "Synth";
    t.instrument = baccan::core::DeviceInstanceModel{1, plugin_id, {}, ""};
    p.tracks.push_back(std::move(t));
    p.next_track_id = 2;
    return p;
}

bool wait_for_install(baccan::audio::AudioGraph& g, const baccan::core::ProjectModel& p) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
        if (g.poll_async_loads()) {
            g.sync_from_project(p);
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

} // namespace

TEST_CASE("M15: VST3 plugins load asynchronously and are installed by poll_async_loads()",
          "[audio][async][m15]") {
    const std::string vst3 = find_test_vst3_id();
    REQUIRE_FALSE(vst3.empty());

    baccan::audio::AudioGraph graph;
    graph.prepare(48000.0, 512);
    graph.set_async_plugin_loading(true);

    const auto project = project_with_instrument(vst3);
    graph.sync_from_project(project);
    const auto* strip = graph.find_strip(1);
    REQUIRE(strip != nullptr);
    CHECK(strip->instrument() == nullptr);   // not blocking: slot empty while loading
    CHECK(graph.is_slot_loading(1, -1));
    CHECK(graph.loading_count() == 1U);

    graph.sync_from_project(project);        // re-sync must not start a second job
    CHECK(graph.loading_count() == 1U);

    REQUIRE(wait_for_install(graph, project));
    REQUIRE(strip->instrument() != nullptr);
    CHECK(std::string(strip->instrument()->id()) == vst3);
    CHECK_FALSE(graph.is_slot_loading(1, -1));
}

TEST_CASE("M15: a superseded async load is discarded", "[audio][async][m15]") {
    const std::string vst3 = find_test_vst3_id();
    REQUIRE_FALSE(vst3.empty());

    baccan::audio::AudioGraph graph;
    graph.prepare(48000.0, 512);
    graph.set_async_plugin_loading(true);

    graph.sync_from_project(project_with_instrument(vst3));
    REQUIRE(graph.is_slot_loading(1, -1));

    // The user switches to a built-in synth before the VST3 finished loading.
    const auto builtin = project_with_instrument("baccan.synth");
    graph.sync_from_project(builtin);
    CHECK_FALSE(graph.is_slot_loading(1, -1));
    REQUIRE(graph.find_strip(1)->instrument() != nullptr);
    CHECK(std::string(graph.find_strip(1)->instrument()->id()) == "baccan.synth");

    // The late VST3 result must not replace the built-in synth.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!graph.poll_async_loads() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(std::string(graph.find_strip(1)->instrument()->id()) == "baccan.synth");
}

TEST_CASE("M15: synchronous loading stays the default (offline render, headless)",
          "[audio][async][m15]") {
    const std::string vst3 = find_test_vst3_id();
    REQUIRE_FALSE(vst3.empty());
    baccan::audio::AudioGraph graph;
    graph.prepare(48000.0, 512);
    graph.sync_from_project(project_with_instrument(vst3));
    REQUIRE(graph.find_strip(1)->instrument() != nullptr);
    CHECK_FALSE(graph.is_slot_loading(1, -1));
}
