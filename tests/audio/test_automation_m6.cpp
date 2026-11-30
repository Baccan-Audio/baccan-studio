#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "audio/rt_alloc_guard.hpp"
#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/project_model.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <string>

using namespace baccan;
using Catch::Approx;

TEST_CASE("AutomationLane piecewise-linear evaluation, CommandBus undo/redo, and .baccan.json lossless round-trip",
          "[automation][m6]") {
    core::CommandBus bus(core::ProjectModel{});
    const std::uint32_t track_id =
        bus.create_track(core::TrackCategory::Instrument, "Synth Track", 0xD49B3DFF);
    REQUIRE(track_id != 0U);

    // Add StripGain and DeviceParam (Cutoff, id 3) automation lanes
    const std::uint32_t gain_lane_id = bus.create_automation_lane(
        track_id, core::AutomationTargetKind::StripGain, -1, 0U);
    const std::uint32_t cutoff_lane_id = bus.create_automation_lane(
        track_id, core::AutomationTargetKind::DeviceParam, -1, 3U);
    REQUIRE(gain_lane_id != 0U);
    REQUIRE(cutoff_lane_id != 0U);

    // Add, move, and delete points on StripGain lane
    const std::uint32_t pt_a = bus.add_automation_point(track_id, gain_lane_id, 1.0, 0.2F);
    const std::uint32_t pt_b = bus.add_automation_point(track_id, gain_lane_id, 3.0, 0.8F);
    const std::uint32_t pt_c = bus.add_automation_point(track_id, gain_lane_id, 5.0, 0.4F);
    REQUIRE(pt_a != 0U);
    REQUIRE(pt_b != 0U);
    REQUIRE(pt_c != 0U);

    REQUIRE(bus.move_automation_point(track_id, gain_lane_id, pt_b, 3.0, 0.6F, false));
    REQUIRE(bus.delete_automation_point(track_id, gain_lane_id, pt_c));

    // Add points on Cutoff lane
    REQUIRE(bus.add_automation_point(track_id, cutoff_lane_id, 0.0, 0.1F) != 0U);
    REQUIRE(bus.add_automation_point(track_id, cutoff_lane_id, 4.0, 0.9F) != 0U);

    const core::AutomationLane* gain_lane =
        bus.model().find_automation_lane(track_id, gain_lane_id);
    const core::AutomationLane* cutoff_lane =
        bus.model().find_automation_lane(track_id, cutoff_lane_id);
    REQUIRE(gain_lane != nullptr);
    REQUIRE(cutoff_lane != nullptr);
    REQUIRE(gain_lane->points.size() == 2U);
    REQUIRE(cutoff_lane->points.size() == 2U);

    // Verify piecewise-linear evaluation at start, midpoint, end, and clamped boundaries
    CHECK(core::evaluate_automation_lane(*gain_lane, 0.0) == Approx(0.2F));
    CHECK(core::evaluate_automation_lane(*gain_lane, 1.0) == Approx(0.2F));
    CHECK(core::evaluate_automation_lane(*gain_lane, 2.0) == Approx(0.4F));
    CHECK(core::evaluate_automation_lane(*gain_lane, 3.0) == Approx(0.6F));
    CHECK(core::evaluate_automation_lane(*gain_lane, 8.0) == Approx(0.6F));

    CHECK(core::evaluate_automation_lane(*cutoff_lane, -1.0) == Approx(0.1F));
    CHECK(core::evaluate_automation_lane(*cutoff_lane, 0.0) == Approx(0.1F));
    CHECK(core::evaluate_automation_lane(*cutoff_lane, 2.0) == Approx(0.5F));
    CHECK(core::evaluate_automation_lane(*cutoff_lane, 4.0) == Approx(0.9F));
    CHECK(core::evaluate_automation_lane(*cutoff_lane, 12.0) == Approx(0.9F));

    // Verify .baccan.json lossless round-trip
    const std::string json_text = core::project_to_json_string(bus.model());
    const auto loaded = core::project_from_json_string(json_text);
    REQUIRE(loaded.has_value());
    CHECK(*loaded == bus.model());

    const core::AutomationLane* loaded_gain =
        loaded->find_automation_lane(track_id, gain_lane_id);
    const core::AutomationLane* loaded_cutoff =
        loaded->find_automation_lane(track_id, cutoff_lane_id);
    REQUIRE(loaded_gain != nullptr);
    REQUIRE(loaded_cutoff != nullptr);
    CHECK(loaded_gain->target_kind == core::AutomationTargetKind::StripGain);
    CHECK(loaded_gain->points.size() == 2U);
    CHECK(loaded_cutoff->target_kind == core::AutomationTargetKind::DeviceParam);
    CHECK(loaded_cutoff->slot_index == -1);
    CHECK(loaded_cutoff->param_id == 3U);
    CHECK(loaded_cutoff->points.size() == 2U);

    // Verify CommandBus::undo() / redo() across delete, move, add, and lane creation
    // Undo adding the 2 Cutoff points
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    // Undo deleting pt_c -> 3 points restored on gain_lane
    REQUIRE(bus.undo());
    gain_lane = bus.model().find_automation_lane(track_id, gain_lane_id);
    REQUIRE(gain_lane != nullptr);
    REQUIRE(gain_lane->points.size() == 3U);
    CHECK(gain_lane->points[1].value == Approx(0.6F));
    CHECK(gain_lane->points[2].beat == Approx(5.0));
    CHECK(gain_lane->points[2].value == Approx(0.4F));

    // Undo moving pt_b -> pt_b value reverts to 0.8F
    REQUIRE(bus.undo());
    gain_lane = bus.model().find_automation_lane(track_id, gain_lane_id);
    REQUIRE(gain_lane != nullptr);
    CHECK(gain_lane->points[1].value == Approx(0.8F));

    // Redo moving pt_b and deleting pt_c -> back to 2 points (0.2 -> 0.6)
    REQUIRE(bus.redo());
    REQUIRE(bus.redo());
    gain_lane = bus.model().find_automation_lane(track_id, gain_lane_id);
    REQUIRE(gain_lane != nullptr);
    REQUIRE(gain_lane->points.size() == 2U);
    CHECK(gain_lane->points[1].value == Approx(0.6F));
}

TEST_CASE("Deleting all automation removes one track's lanes, or every lane, in one undo step",
          "[automation][delete-all]") {
    core::CommandBus bus(core::ProjectModel{});
    const std::uint32_t first = bus.create_track(core::TrackCategory::Instrument, "First", 0xD49B3DFF);
    const std::uint32_t second = bus.create_track(core::TrackCategory::Instrument, "Second", 0xD49B3DFF);
    for (const std::uint32_t track : {first, second}) {
        REQUIRE(bus.set_automation_lane_points(track, core::AutomationTargetKind::StripGain, -1, 0U,
                                               {{0.0, 0.2F}, {4.0, 0.8F}}, true) != 0U);
        REQUIRE(bus.create_automation_lane(track, core::AutomationTargetKind::StripPan, -1, 0U) != 0U);
    }
    const auto lanes = [&](std::uint32_t track) { return bus.model().find_track(track)->automation_lanes.size(); };
    const core::ProjectModel before = bus.model();

    CHECK(bus.remove_all_automation(first) == 2U);
    CHECK(lanes(first) == 0U);
    CHECK(lanes(second) == 2U);
    CHECK(bus.remove_all_automation(first) == 0U); // nothing left: no undo step
    REQUIRE(bus.undo());
    CHECK(bus.model() == before);

    CHECK(bus.remove_all_automation(0U) == 4U);
    CHECK(lanes(first) == 0U);
    CHECK(lanes(second) == 0U);
    REQUIRE(bus.undo());
    CHECK(bus.model() == before);
}

TEST_CASE("AudioGraph evaluates Automation Lanes on the RT thread with 0 allocations",
          "[automation][m6]") {
    constexpr std::uint32_t kFrames = 256;
    core::CommandBus bus(core::make_first_playable_demo_project());
    audio::AudioEngine engine;
    engine.graph().prepare(48000.0, kFrames);
    bus.set_change_listener([&](const core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());

    // Set StripPan lane: 0.0 (beat 0) -> 1.0 (beat 4) and Cutoff (param_id 3): 0.1 -> 0.9 on Track 1
    const std::uint32_t pan_lane_id = bus.set_automation_lane_points(
        1U, core::AutomationTargetKind::StripPan, -1, 0U, {{0.0, 0.0F}, {4.0, 1.0F}}, true);
    const std::uint32_t cutoff_lane_id = bus.set_automation_lane_points(
        1U, core::AutomationTargetKind::DeviceParam, -1, 3U, {{0.0, 0.1F}, {4.0, 0.9F}}, true);
    REQUIRE(pan_lane_id != 0U);
    REQUIRE(cutoff_lane_id != 0U);

    audio::ChannelStrip* track1 = engine.graph().find_strip(1U);
    REQUIRE(track1 != nullptr);
    REQUIRE(track1->instrument() != nullptr);

    std::array<float, kFrames> out_l{};
    std::array<float, kFrames> out_r{};

    // Swap pending plan before entering strict RT guard, then start playback from beat 0
    engine.transport().set_sample_position(0);
    engine.transport().set_playing(true);
    engine.process_block(out_l.data(), out_r.data(), kFrames);

    // At 120 BPM, 48000 Hz: 2 beats = 48000 samples = 187.5 blocks of 256 frames.
    // Block 0 already ran 256 samples; run 187 more blocks so segment midpoint lands at beat ~2.0.
    audio::reset_rt_alloc_violations();
    {
        const audio::ScopedRtAudioGuard guard;
        for (int block = 1; block < 188; ++block) {
            engine.process_block(out_l.data(), out_r.data(), kFrames);
        }
    }
    REQUIRE(audio::rt_alloc_violations() == 0);
    CHECK(engine.transport().beat_position() == Approx(2.00533).margin(0.02));

    // At beat ~2.0: StripPan normalized 0.5 -> pan 0.0; Cutoff normalized -> 0.5
    CHECK(track1->pan() == Approx(0.0F).margin(0.02F));
    CHECK(track1->instrument()->get_param_normalized(3U) == Approx(0.5F).margin(0.02F));
}

TEST_CASE("McpServer automation_set_lane and automation_clear_lane control automation by param slug with Undo/Redo",
          "[automation][m6]") {
    audio::AudioEngine engine;
    core::CommandBus bus(core::make_first_playable_demo_project());
    bus.set_change_listener([&](const core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());

    ai::McpServer mcp(bus, engine);

    // 1. Call automation_set_lane by param slug "cutoff" on Track 1's instrument
    const auto set_resp = nlohmann::json::parse(mcp.handle_jsonrpc_message(
        R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"automation_set_lane","arguments":{"track_id":1,"target":"device_param","slot_role":"instrument","param_name":"cutoff","points":[{"beat":0.0,"value":0.2},{"beat":4.0,"value":0.9}]}}})"));
    REQUIRE(set_resp["result"]["structuredContent"]["ok"].get<bool>());
    const std::uint32_t lane_id =
        set_resp["result"]["structuredContent"]["lane_id"].get<std::uint32_t>();
    REQUIRE(lane_id != 0U);
    CHECK(set_resp["result"]["structuredContent"]["param_id"].get<std::uint32_t>() == 3U);
    CHECK(set_resp["result"]["structuredContent"]["point_count"].get<std::size_t>() == 2U);

    // 2. Read baccan://tracks/1 to confirm automation_lanes contains the lane with 2 points
    const auto track_res = nlohmann::json::parse(mcp.handle_jsonrpc_message(
        R"({"jsonrpc":"2.0","id":2,"method":"resources/read","params":{"uri":"baccan://tracks/1"}})"));
    const auto track_payload =
        nlohmann::json::parse(track_res["result"]["contents"][0]["text"].get<std::string>());
    REQUIRE(track_payload["automation_lanes"].size() == 1U);
    const auto& lane_json = track_payload["automation_lanes"][0];
    CHECK(lane_json["lane_id"].get<std::uint32_t>() == lane_id);
    CHECK(lane_json["target"] == "device_param");
    CHECK(lane_json["slot_index"].get<int>() == -1);
    CHECK(lane_json["param_id"].get<std::uint32_t>() == 3U);
    REQUIRE(lane_json["points"].size() == 2U);
    CHECK(lane_json["points"][0]["beat"].get<double>() == Approx(0.0));
    CHECK(lane_json["points"][0]["value"].get<float>() == Approx(0.2F));
    CHECK(lane_json["points"][1]["beat"].get<double>() == Approx(4.0));
    CHECK(lane_json["points"][1]["value"].get<float>() == Approx(0.9F));

    // 3. Call automation_clear_lane
    const std::string clear_req =
        R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"automation_clear_lane","arguments":{"track_id":1,"lane_id":)" +
        std::to_string(lane_id) + R"(}}})";
    const auto clear_resp = nlohmann::json::parse(mcp.handle_jsonrpc_message(clear_req));
    REQUIRE(clear_resp["result"]["structuredContent"]["ok"].get<bool>());
    CHECK(bus.model().find_automation_lane(1U, lane_id) == nullptr);

    // 4. Verify bus.undo() restores the lane, and bus.redo() clears it again
    REQUIRE(bus.undo());
    const core::AutomationLane* restored = bus.model().find_automation_lane(1U, lane_id);
    REQUIRE(restored != nullptr);
    REQUIRE(restored->points.size() == 2U);
    CHECK(restored->points[0].value == Approx(0.2F));
    CHECK(restored->points[1].value == Approx(0.9F));

    REQUIRE(bus.redo());
    CHECK(bus.model().find_automation_lane(1U, lane_id) == nullptr);
}
