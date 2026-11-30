// The Audio Editor over MCP: measure, edit (one undo step each), refusals, samples, open.
#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <unistd.h>

#include <cmath>
#include <filesystem>
#include <numbers>
#include <string>
#include <thread>

using nlohmann::json;
using Catch::Approx;
namespace core = baccan::core;
namespace fs = std::filesystem;

namespace {

json rpc(baccan::ai::McpServer& mcp, const std::string& method, const json& params) {
    const json req{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}};
    return json::parse(mcp.handle_jsonrpc_message(req.dump()));
}

json once(baccan::ai::McpServer& mcp, const std::string& tool, const json& args) {
    return rpc(mcp, "tools/call", {{"name", tool}, {"arguments", args}})["result"]["structuredContent"];
}

/// As a client does it: asks again (sleeping on its own side) while the work runs in the background.
json call(baccan::ai::McpServer& mcp, const std::string& tool, const json& args) {
    json res = once(mcp, tool, args);
    for (int i = 0; i < 6000; ++i) {
        const bool running = res.contains("state") && res["state"] == "running";
        const bool measuring = res.contains("audio") && (res["audio"] == "loading" ||
                                                          (res.contains("measurements") &&
                                                           res["measurements"]["state"] == "measuring"));
        if (!running && !measuring) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        res = running ? once(mcp, "audio_edit_status", json::object()) : once(mcp, tool, args);
    }
    return res;
}

} // namespace

TEST_CASE("MCP Audio Editor tools", "[mcp][audio-edit]") {
    const fs::path dir = fs::temp_directory_path() / ("baccan-mcp-audio-edit-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    baccan::audio::AudioEngine engine;
    core::CommandBus bus(core::make_empty_project());
    baccan::ai::McpServer mcp(bus, engine);
    mcp.set_recording_context(nullptr, [&dir] { return dir / "recordings"; });
    mcp.set_sample_dir_provider([&dir] { return dir / "samples"; });

    // Two seconds of a 1 kHz sine at -20 dBFS.
    auto sine = std::make_shared<core::AudioClipBuffer>();
    sine->sample_rate = 48000;
    for (int i = 0; i < 96000; ++i) {
        sine->samples_l.push_back(0.1F * static_cast<float>(std::sin(2.0 * std::numbers::pi * 1000.0 * i / 48000.0)));
    }
    sine->samples_r = sine->samples_l;
    const auto track = bus.create_track(core::TrackCategory::Audio, "Voice");
    const auto clip = bus.create_audio_clip(track, "take", 0.0, 4.0, "", sine);
    const auto with = [&](json extra) {
        extra["track_id"] = track;
        extra["clip_id"] = clip;
        return extra;
    };
    const auto model = [&]() -> const core::ClipModel& { return *bus.model().find_clip(track, clip); };

    const json tools = rpc(mcp, "tools/list", json::object())["result"]["tools"];
    for (const char* name : {"audio_clip_info", "audio_clip_edit", "audio_edit_status", "audio_editor_open"}) {
        CHECK(std::ranges::any_of(tools, [name](const json& t) { return t["name"] == name; }));
    }

    json info = call(mcp, "audio_clip_info", with(json::object()));
    REQUIRE(info["ok"] == true);
    CHECK(info["length_frames"] == 96000);
    CHECK(info["channels"] == "mono");
    CHECK(info["frozen"] == false);
    CHECK(info["pitch_edits"] == false);
    REQUIRE(info["measurements"]["state"] == "ready");
    CHECK(info["measurements"]["peak_dbfs"].get<double>() == Approx(-20.0).margin(0.01));
    CHECK(info["measurements"]["loudness_lufs"].get<double>() == Approx(-20.0).margin(0.15));
    info = call(mcp, "audio_clip_info", with({{"start", 0}, {"end", 4800}}));
    CHECK(info["measurements"]["loudness_lufs"].is_null());
    CHECK(info["measurements"]["selection"]["end"] == 4800);

    // A request never waits for the work: it says "running" and the client polls.
    const auto before = std::chrono::steady_clock::now();
    json first = once(mcp, "audio_clip_edit", with({{"operation", "reverse"}, {"wait_ms", 60000}}));
    CHECK(std::chrono::steady_clock::now() - before < std::chrono::seconds(5));
    const json first_job = first["job"];
    while (first["state"] == "running") {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        first = once(mcp, "audio_edit_status", json::object());
    }
    CHECK(first["job"] == first_job);
    REQUIRE(bus.undo());

    const auto steps = bus.undo_count();
    json res = call(mcp, "audio_clip_edit",
                    with({{"operation", "normalize_loudness"}, {"lufs", -16}}));
    REQUIRE(res["ok"] == true);
    REQUIRE(res["state"] == "done");
    CHECK(res["changed"] == true);
    CHECK(bus.undo_count() == steps + 1);
    CHECK(res["file"].get<std::string>().find((dir / "recordings").string()) == 0);
    info = call(mcp, "audio_clip_info", with(json::object()));
    CHECK(info["measurements"]["loudness_lufs"].get<double>() == Approx(-16.0).margin(0.05));
    CHECK(call(mcp, "command_undo", json::object())["ok"] == true);
    CHECK(model().audio_buffer == sine);

    // Seconds and gain; then a split at a timeline beat.
    res = call(mcp, "audio_clip_edit", with({{"operation", "gain"}, {"gain_db", -6}, {"start_seconds", 0.5},
                                             {"end_seconds", 1.0}}));
    REQUIRE(res["state"] == "done");
    CHECK(res["selection"]["start"] == 24000);
    CHECK(res["selection"]["end"] == 48000);
    CHECK(model().audio_buffer->samples_l[24012] == Approx(sine->samples_l[24012] * std::pow(10.0F, -0.3F)));
    CHECK(model().audio_buffer->samples_l[12] == sine->samples_l[12]);
    res = call(mcp, "audio_clip_edit", with({{"operation", "split"}, {"at_beat", 1.5}}));
    REQUIRE(res["state"] == "done");
    CHECK(res["clip_id"] != clip);
    CHECK(model().length_beats == Approx(1.5));

    // Copy and paste through the clipboard.
    res = call(mcp, "audio_clip_edit", with({{"operation", "copy"}, {"start", 0}, {"end", 1000}}));
    CHECK(res["clipboard_frames"] == 1000);
    CHECK(res["changed"] == false);
    res = call(mcp, "audio_clip_edit", with({{"operation", "paste"}, {"start", 0}}));
    CHECK(res["selection"]["end"] == 1000);
    CHECK(model().length_beats == Approx(1.5 + 1000.0 / 24000.0));
    CHECK(call(mcp, "audio_edit_status", json::object())["operation"] == "paste");

    res = call(mcp, "audio_clip_edit",
               with({{"operation", "save_sample"}, {"start", 0}, {"end", 2000}}));
    REQUIRE(res["state"] == "done");
    CHECK(fs::exists(res["file"].get<std::string>()));

    // Refusals: bad arguments, missing gain, unknown clip, frozen track, no window.
    const auto revision = bus.revision();
    const auto refused = [&](const json& args) {
        const json r = call(mcp, "audio_clip_edit", args);
        return r["ok"] == false && r.contains("error");
    };
    CHECK(refused(with({{"operation", "explode"}})));
    CHECK(refused(with({{"operation", "gain"}})));
    CHECK(refused(with({{"operation", "gain"}, {"gain_db", "loud"}})));
    CHECK(refused(with({{"operation", "silence"}, {"start", 100}, {"end", 50}})));
    CHECK(refused(with({{"operation", "silence"}, {"start", -1}})));
    CHECK(refused(with({{"operation", "mono"}, {"channel", "both"}})));
    CHECK(refused(with({{"operation", "delete"}})));
    CHECK(refused({{"track_id", track}, {"clip_id", 9999}, {"operation", "silence"}}));
    CHECK(refused({{"operation", "silence"}}));
    CHECK(refused(with({{"operation", "split"}, {"at_beat", 9.0e14}}))); // far past the end, no overflow
    CHECK(call(mcp, "audio_editor_open", with(json::object()))["error"]["code"] == "no_window");
    CHECK(bus.revision() == revision);

    REQUIRE(bus.freeze_track(track, {model()}));
    res = call(mcp, "audio_clip_edit", with({{"operation", "silence"}}));
    CHECK(res["error"]["message"].get<std::string>().find("frozen") != std::string::npos);
    CHECK(call(mcp, "audio_clip_info", with(json::object()))["frozen"] == true);

    std::uint32_t opened = 0;
    std::optional<core::FrameRange> selected;
    bool zoomed = false;
    mcp.set_audio_editor_opener(
        [&](std::uint32_t, std::uint32_t id, std::optional<core::FrameRange> range, bool zoom) {
            opened = id;
            selected = range;
            zoomed = zoom;
        });
    CHECK(call(mcp, "audio_editor_open", with({{"start", 10}, {"end", 20}, {"zoom_to_selection", true}}))["ok"] ==
          true);
    CHECK(zoomed);
    CHECK(opened == clip);
    REQUIRE(selected.has_value());
    CHECK(*selected == core::FrameRange{10, 20});
    CHECK(call(mcp, "audio_editor_open", with(json::object()))["ok"] == true);
    CHECK_FALSE(selected.has_value());
    fs::remove_all(dir);
}

TEST_CASE("MCP Audio Editor tools on a clip that follows the tempo", "[mcp][audio-edit][tempo-follow]") {
    const fs::path dir = fs::temp_directory_path() / ("baccan-mcp-audio-follow-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    baccan::audio::AudioEngine engine;
    core::CommandBus bus(core::make_empty_project());
    baccan::ai::McpServer mcp(bus, engine);
    mcp.set_recording_context(nullptr, [&dir] { return dir / "recordings"; });
    REQUIRE(bus.set_transport_bpm(150.0));
    auto audio = std::make_shared<core::AudioClipBuffer>();
    audio->sample_rate = 48000;
    for (int i = 0; i < 96000; ++i) {
        audio->samples_l.push_back(static_cast<float>(i % 480) / 1000.0F);
    }
    audio->samples_r = audio->samples_l;
    const auto track = bus.create_track(core::TrackCategory::Audio, "Voice");
    const auto clip = bus.create_audio_clip(track, "take", 8.0, 4.0, "", audio, 0.0, 1.0, true,
                                            core::SourceTempo{120.0, {}}, true);
    const auto with = [&](json extra) {
        extra["track_id"] = track;
        extra["clip_id"] = clip;
        return extra;
    };
    const auto model = [&]() -> const core::ClipModel& { return *bus.model().find_clip(track, clip); };

    json info = call(mcp, "audio_clip_info", with(json::object()));
    REQUIRE(info["ok"] == true);
    CHECK(info["length_frames"] == 96000);
    CHECK(info["follow_tempo"] == true);
    CHECK(info["source_bpm"] == 120.0);
    CHECK(info["speed"].get<double>() == Approx(1.25));

    json res = call(mcp, "audio_clip_edit", with({{"operation", "delete"}, {"start", 24000}, {"end", 48000}}));
    REQUIRE(res["state"] == "done");
    CHECK(model().length_beats == Approx(3.0));
    CHECK(model().follow_tempo);
    res = call(mcp, "audio_clip_edit", with({{"operation", "split"}, {"at_beat", 9.0}}));
    REQUIRE(res["state"] == "done");
    const core::ClipModel& right = *bus.model().find_clip(track, res["clip_id"].get<std::uint32_t>());
    CHECK(right.start_beat == Approx(9.0));
    CHECK(right.source_offset_beats == Approx(model().source_offset_beats + 1.0));
    fs::remove_all(dir);
}
