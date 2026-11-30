// D-022 over MCP: clip_set_tempo, the tempo options of clip_create_audio and what the track resource
// reports.
#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "core/clip_tempo.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

#include <unistd.h>

using nlohmann::json;
using Catch::Approx;
using namespace baccan;
namespace fs = std::filesystem;

namespace {

json call(ai::McpServer& mcp, const std::string& tool, const json& args) {
    const json req{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
                   {"params", {{"name", tool}, {"arguments", args}}}};
    const json resp = json::parse(mcp.handle_jsonrpc_message(req.dump()));
    return resp["result"]["structuredContent"];
}

json clips_of(ai::McpServer& mcp, std::uint32_t track) {
    const json req{{"jsonrpc", "2.0"}, {"id", 2}, {"method", "resources/read"},
                   {"params", {{"uri", "baccan://tracks/" + std::to_string(track)}}}};
    const json resp = json::parse(mcp.handle_jsonrpc_message(req.dump()));
    return json::parse(resp["result"]["contents"][0]["text"].get<std::string>())["clips"];
}

} // namespace

TEST_CASE("MCP: tempo settings of audio clips", "[mcp][tempo-follow]") {
    const fs::path dir = fs::temp_directory_path() / ("baccan_mcp_tempo_" + std::to_string(::getpid()));
    fs::create_directories(dir);
    const fs::path wav = dir / "loop.wav";
    std::vector<float> tone(4U * 48000U);
    for (std::size_t i = 0; i < tone.size(); ++i) {
        tone[i] = 0.3F * static_cast<float>(std::sin(static_cast<double>(i) * 0.03));
    }
    REQUIRE(core::write_wav_file(wav, tone.data(), tone.data(), tone.size(), 48000));

    audio::AudioEngine engine;
    audio::TempoStretchService stretcher{audio::TempoStretchService::Options{std::chrono::milliseconds(1)}};
    engine.set_stretch_service(&stretcher);
    core::CommandBus bus(core::make_empty_project());
    bus.set_change_listener([&engine](const core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());
    ai::McpServer mcp(bus, engine);

    const auto listed = json::parse(mcp.handle_jsonrpc_message(R"({"jsonrpc":"2.0","id":9,"method":"tools/list"})"));
    bool found = false;
    for (const auto& t : listed["result"]["tools"]) {
        found = found || t["name"] == "clip_set_tempo";
    }
    CHECK(found);

    const std::uint32_t track = bus.create_track(core::TrackCategory::Audio, "Loop", 0xE0A030FFU, "");
    // natural unless asked
    const json plain = call(mcp, "clip_create_audio",
                            {{"track_id", track}, {"audio_path", wav.string()}, {"start_beat", 0.0}});
    REQUIRE(plain["ok"].get<bool>());
    const std::uint32_t a = plain["clip_id"];
    CHECK_FALSE(bus.model().find_clip(track, a)->follow_tempo);
    CHECK(clips_of(mcp, track)[0]["follow_tempo"] == false);
    CHECK(clips_of(mcp, track)[0]["source_bpm"].is_null());

    // a file of known tempo, imported following, from half a second in (1 beat at 120)
    const json following = call(mcp, "clip_create_audio",
                                {{"track_id", track}, {"audio_path", wav.string()}, {"start_beat", 16.0},
                                 {"source_offset_beats", 1.0}, {"follow_tempo", true}, {"source_bpm", 90.0}});
    REQUIRE(following["ok"].get<bool>());
    const core::ClipModel* b = bus.model().find_clip(track, following["clip_id"]);
    CHECK(b->follow_tempo);
    CHECK(b->source_tempo.bpm == 90.0);
    CHECK(b->source_offset_beats == Approx(0.75)); // half a second at 90
    CHECK(b->length_beats == Approx(5.25));        // 3.5 s at 90
    // following without saying the tempo: taken to be the project's
    const json assumed = call(mcp, "clip_create_audio",
                              {{"track_id", track}, {"audio_path", wav.string()}, {"start_beat", 32.0},
                               {"follow_tempo", true}});
    const core::ClipModel* c = bus.model().find_clip(track, assumed["clip_id"]);
    CHECK(c->source_tempo.bpm == Approx(120.0));
    CHECK(c->length_beats == Approx(8.0));
    CHECK(c->source_offset_beats == 0.0);

    // several clips in one undo step
    const auto undo = bus.undo_count();
    const json set = call(mcp, "clip_set_tempo",
                          {{"clips", json::array({{{"track_id", track}, {"clip_id", a}},
                                                  {{"track_id", track}, {"clip_id", assumed["clip_id"]}}})},
                           {"follow_tempo", true}, {"source_bpm", 100.0}, {"preserve_pitch", true}});
    REQUIRE(set["ok"].get<bool>());
    CHECK(set["changed"] == 2);
    CHECK(bus.undo_count() == undo + 1);
    CHECK(set["clips"][0]["follow_tempo"] == true);
    CHECK(set["clips"][0]["source_bpm"] == 100.0);
    CHECK(set["clips"][0]["length_beats"].get<double>() == Approx(4.0 * 100.0 / 60.0));
    REQUIRE(stretcher.wait_idle(std::chrono::seconds(30)));
    CHECK(clips_of(mcp, track)[0]["tempo_stretch"] == "ready");
    REQUIRE(call(mcp, "command_undo", json::object())["ok"].get<bool>());
    CHECK_FALSE(bus.model().find_clip(track, a)->follow_tempo);

    // nothing to change is not an error and stores nothing
    const json same = call(mcp, "clip_set_tempo",
                           {{"track_id", track}, {"clip_id", a}, {"follow_tempo", false}});
    CHECK(same["ok"].get<bool>());
    CHECK(same["changed"] == 0);
    CHECK(bus.undo_count() == undo);

    // refusals
    const auto refused = [&](const json& args) {
        const json out = call(mcp, "clip_set_tempo", args);
        return !out["ok"].get<bool>() && !out["error"].get<std::string>().empty();
    };
    CHECK(refused(json::object()));
    CHECK(refused({{"track_id", track}, {"clip_id", a}}));
    CHECK(refused({{"track_id", track}, {"clip_id", 999}, {"follow_tempo", true}}));
    CHECK(refused({{"track_id", track}, {"clip_id", a}, {"follow_tempo", "yes"}}));
    CHECK(refused({{"track_id", track}, {"clip_id", a}, {"source_bpm", 5.0}}));
    CHECK(refused({{"track_id", track}, {"clip_id", a}, {"source_bpm", "fast"}}));
    CHECK(refused({{"clips", json::array({1, 2})}, {"follow_tempo", true}}));
    CHECK(refused({{"track_id", -1}, {"clip_id", a}, {"follow_tempo", true}}));
    CHECK(bus.undo_count() == undo);

    // the band split of a followed clip lands on the same part of the audio and follows too
    const json stems = call(mcp, "ai_separate_stems",
                            {{"track_id", track}, {"clip_id", following["clip_id"]},
                             {"output_dir", (dir / "stems").string()}});
    REQUIRE(stems["ok"].get<bool>());
    const core::ClipModel* source = bus.model().find_clip(track, following["clip_id"]);
    for (const auto& stem : stems["stems"]) {
        const core::ClipModel* s = bus.model().find_clip(stem["track_id"], stem["clip_id"]);
        REQUIRE(s != nullptr);
        CHECK(s->follow_tempo);
        CHECK(s->source_tempo == source->source_tempo);
        CHECK(s->source_offset_beats == source->source_offset_beats);
        CHECK(s->length_beats == source->length_beats);
    }

    // frozen tracks are named
    REQUIRE(bus.freeze_track(track, {*bus.model().find_clip(track, a)}));
    CHECK(refused({{"track_id", track}, {"clip_id", a}, {"follow_tempo", true}}));

    engine.set_stretch_service(nullptr);
    std::error_code ec;
    fs::remove_all(dir, ec);
}
