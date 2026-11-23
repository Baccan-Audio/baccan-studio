#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <string>

using nlohmann::json;
using Catch::Approx;

namespace {

json call(baccan::ai::McpServer& mcp, const std::string& tool, const json& args) {
    const json req{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
                   {"params", {{"name", tool}, {"arguments", args}}}};
    const json resp = json::parse(mcp.handle_jsonrpc_message(req.dump()));
    return resp["result"]["structuredContent"];
}

} // namespace

TEST_CASE("MCP editing tools: split, duplicate, paste, trim, params, quantize, tracks (all undoable)",
          "[mcp][m22]") {
    baccan::audio::AudioEngine engine;
    baccan::core::CommandBus bus(baccan::core::make_empty_project());
    bus.set_change_listener([&engine](const baccan::core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());
    baccan::ai::McpServer mcp(bus, engine);

    const auto tools = json::parse(mcp.handle_jsonrpc_message(R"({"jsonrpc":"2.0","id":9,"method":"tools/list"})"));
    std::string names;
    for (const auto& t : tools["result"]["tools"]) {
        names += t["name"].get<std::string>() + " ";
    }
    for (const char* n : {"clip_split", "clip_duplicate", "clip_paste", "clip_rename", "clip_trim_start",
                          "clip_set_audio_params", "midi_quantize", "track_move", "track_duplicate",
                          "track_set_color"}) {
        CHECK(names.find(n) != std::string::npos);
    }

    const std::uint32_t track = bus.model().tracks.front().track_id;
    const auto created = call(mcp, "clip_create_midi",
                              {{"track_id", track}, {"start_beat", 0.0}, {"length_beats", 4.0},
                               {"notes_array", json::array({{{"pitch", 60}, {"start_beat", 0.1}, {"length_beats", 1.0}},
                                                            {{"pitch", 64}, {"start_beat", 2.4}, {"length_beats", 1.0}}})}});
    const std::uint32_t clip = created["clip_id"];

    const auto split = call(mcp, "clip_split", {{"track_id", track}, {"clip_id", clip}, {"at_beat", 2.0}});
    REQUIRE(split["ok"].get<bool>());
    const std::uint32_t right = split["new_clip_id"];
    CHECK(bus.model().find_clip(track, clip)->length_beats == 2.0);

    CHECK(call(mcp, "clip_rename", {{"track_id", track}, {"clip_id", right}, {"name", "Verse"}})["ok"].get<bool>());
    CHECK(bus.model().find_clip(track, right)->name == "Verse");

    const auto dup = call(mcp, "clip_duplicate", {{"clips", json::array({{{"track_id", track}, {"clip_id", right}}})}});
    REQUIRE(dup["ok"].get<bool>());
    CHECK(dup["clips"][0]["start_beat"].get<double>() == 4.0); // the right clip spans 2..4: the copy follows it

    const auto pasted = call(mcp, "clip_paste", {{"clips", json::array({{{"track_id", track}, {"clip_id", clip}}})},
                                                 {"at_beat", 16.0}});
    REQUIRE(pasted["ok"].get<bool>());
    CHECK(pasted["clips"][0]["start_beat"].get<double>() == 16.0);

    CHECK(call(mcp, "clip_trim_start", {{"track_id", track}, {"clip_id", right}, {"new_start_beat", 3.0}})["ok"].get<bool>());
    CHECK(call(mcp, "midi_quantize", {{"track_id", track}, {"clip_id", clip}, {"grid_beats", 0.5}})["ok"].get<bool>());
    CHECK(bus.model().find_clip(track, clip)->notes[0].start_beat == 0.0);
    CHECK_FALSE(call(mcp, "clip_set_audio_params", {{"track_id", track}, {"clip_id", clip}, {"gain_db", -3.0}})["ok"].get<bool>()); // MIDI clip

    const auto copy = call(mcp, "track_duplicate", {{"track_id", track}});
    REQUIRE(copy["ok"].get<bool>());
    CHECK(call(mcp, "track_move", {{"track_id", copy["new_track_id"]}, {"to_index", 0}})["ok"].get<bool>());
    CHECK(bus.model().tracks.front().track_id == copy["new_track_id"].get<std::uint32_t>());
    CHECK(call(mcp, "track_set_color", {{"track_id", track}, {"color_rgba", 0x336699FFU}})["ok"].get<bool>());

    // Every step went through the CommandBus: undo them all and land on the starting project.
    const baccan::core::ProjectModel start = baccan::core::make_empty_project();
    while (bus.can_undo()) {
        REQUIRE(bus.undo());
    }
    CHECK(bus.model().tracks.size() == start.tracks.size());
    CHECK(bus.model().tracks.front().clips.empty());
}

TEST_CASE("MCP midi_quantize reports ok even when every note is already on the grid", "[mcp][m22]") {
    baccan::audio::AudioEngine engine;
    baccan::core::CommandBus bus(baccan::core::make_empty_project());
    baccan::ai::McpServer mcp(bus, engine);
    const std::uint32_t track = bus.model().tracks.front().track_id;
    const auto clip = call(mcp, "clip_create_midi", {{"track_id", track}, {"start_beat", 0.0}, {"length_beats", 4.0},
        {"notes_array", json::array({{{"pitch", 60}, {"start_beat", 1.0}, {"length_beats", 1.0}}})}})["clip_id"];
    const auto res = call(mcp, "midi_quantize", {{"track_id", track}, {"clip_id", clip}, {"grid_beats", 0.5}});
    CHECK(res["ok"].get<bool>());
    CHECK_FALSE(res["changed"].get<bool>());
    CHECK_FALSE(call(mcp, "midi_quantize", {{"track_id", track}, {"clip_id", 9999}, {"grid_beats", 0.5}})["ok"].get<bool>());
}

TEST_CASE("MCP glide and merge tools (M23)", "[mcp][m23]") {
    baccan::audio::AudioEngine engine;
    baccan::core::CommandBus bus(baccan::core::make_empty_project());
    bus.set_change_listener([&engine](const baccan::core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());
    baccan::ai::McpServer mcp(bus, engine);

    const auto tools = json::parse(mcp.handle_jsonrpc_message(R"({"jsonrpc":"2.0","id":9,"method":"tools/list"})"));
    std::string names;
    for (const auto& t : tools["result"]["tools"]) {
        names += t["name"].get<std::string>() + " ";
    }
    for (const char* n : {"midi_set_glide", "clip_merge", "track_merge_clips"}) {
        CHECK(names.find(n) != std::string::npos);
    }

    const std::uint32_t track = bus.model().tracks.front().track_id;
    const auto created = call(mcp, "clip_create_midi",
                              {{"track_id", track}, {"start_beat", 0.0}, {"length_beats", 4.0},
                               {"notes_array", json::array({{{"pitch", 60}, {"start_beat", 0.0}, {"length_beats", 2.0},
                                                             {"bend_end", 5.0}},
                                                            {{"pitch", 64}, {"start_beat", 2.0}, {"length_beats", 1.0}}})}});
    const std::uint32_t clip = created["clip_id"];
    const auto& notes = bus.model().find_clip(track, clip)->notes;
    REQUIRE(notes.size() == 2);
    CHECK(notes[0].bend_end == 5.0F);

    const std::uint32_t second = notes[1].note_id;
    const auto g = call(mcp, "midi_set_glide", {{"track_id", track}, {"clip_id", clip}, {"note_ids", json::array({second})},
                                                {"bend_start", -3.0}, {"bend_end", 2.0}});
    REQUIRE(g["ok"].get<bool>());
    CHECK(bus.model().find_clip(track, clip)->notes[1].bend_start == -3.0F);
    CHECK(bus.model().find_clip(track, clip)->notes[1].bend_end == 2.0F);
    // Reading the project shows the glide.
    REQUIRE(bus.undo());
    CHECK(bus.model().find_clip(track, clip)->notes[1].bend_end == 0.0F);

    const auto split = call(mcp, "clip_split", {{"track_id", track}, {"clip_id", clip}, {"at_beat", 2.0}});
    REQUIRE(split["ok"].get<bool>());
    const auto merged = call(mcp, "clip_merge", {{"track_id", track},
                                                 {"clip_ids", json::array({clip, split["new_clip_id"]})}});
    CHECK(merged["ok"].get<bool>());
    CHECK(merged["clip_id"].get<std::uint32_t>() == clip);
    CHECK_FALSE(call(mcp, "track_merge_clips", {{"track_id", track}})["ok"].get<bool>()); // only one clip left
}

TEST_CASE("MCP group tracks: create, route, group, loop rejection, mixer resource (M24)",
          "[mcp][m24]") {
    baccan::audio::AudioEngine engine;
    baccan::core::CommandBus bus(baccan::core::make_empty_project());
    bus.set_change_listener([&engine](const baccan::core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());
    baccan::ai::McpServer mcp(bus, engine);

    const auto tools = json::parse(mcp.handle_jsonrpc_message(R"({"jsonrpc":"2.0","id":9,"method":"tools/list"})"));
    std::string names;
    for (const auto& t : tools["result"]["tools"]) {
        names += t["name"].get<std::string>() + " ";
    }
    CHECK(names.find("track_set_output") != std::string::npos);
    CHECK(names.find("track_group") != std::string::npos);
    for (const char* n : {"track_freeze", "track_unfreeze", "track_bounce", "export_stems", "plugin_set_sidechain"}) {
        CHECK(names.find(n) != std::string::npos);
    }
    // unfreezing a track that is not frozen is an error, not a crash
    CHECK_FALSE(call(mcp, "track_unfreeze", {{"track_id", 1}})["ok"].get<bool>());

    const std::uint32_t src = bus.model().tracks.front().track_id;
    const auto g = call(mcp, "track_create", {{"name", "Drums"}, {"kind", "group"}});
    REQUIRE(g["ok"].get<bool>());
    CHECK(g["kind"] == "group");
    const std::uint32_t gid = g["track_id"];

    CHECK(call(mcp, "track_set_output", {{"track_id", src}, {"output_track_id", gid}})["ok"].get<bool>());
    CHECK(bus.model().find_track(src)->output_track_id == gid);
    CHECK_FALSE(call(mcp, "track_set_output", {{"track_id", gid}, {"output_track_id", gid}})["ok"].get<bool>());

    const auto grouped = call(mcp, "track_group", {{"track_ids", json::array({src})}, {"name", "Bus"}});
    REQUIRE(grouped["ok"].get<bool>());
    CHECK(bus.model().find_track(src)->output_track_id == grouped["group_track_id"].get<std::uint32_t>());

    const json req{{"jsonrpc", "2.0"}, {"id", 2}, {"method", "resources/read"},
                   {"params", {{"uri", "baccan://mixer/routing"}}}};
    const std::string text = mcp.handle_jsonrpc_message(req.dump());
    CHECK(text.find("output_track_id") != std::string::npos);

    CHECK(call(mcp, "track_set_output", {{"track_id", src}, {"output_track_id", 0}})["ok"].get<bool>());
    REQUIRE(bus.undo());
    CHECK(bus.model().find_track(src)->output_track_id != 0);
}

TEST_CASE("MCP tempo map tools (M25)", "[mcp][m25]") {
    baccan::audio::AudioEngine engine;
    baccan::core::CommandBus bus(baccan::core::make_empty_project());
    bus.set_change_listener([&engine](const baccan::core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());
    baccan::ai::McpServer mcp(bus, engine);

    CHECK(call(mcp, "tempo_set_point", {{"beat", 8.0}, {"bpm", 90.0}, {"ramp", true}})["ok"].get<bool>());
    CHECK(call(mcp, "tempo_set_point", {{"beat", 16.0}, {"bpm", 150.0}})["ok"].get<bool>());
    CHECK(call(mcp, "signature_set", {{"beat", 8.0}, {"numerator", 3}, {"denominator", 4}})["ok"].get<bool>());
    CHECK_FALSE(call(mcp, "signature_set", {{"beat", 8.0}, {"numerator", 3}, {"denominator", 3}})["ok"].get<bool>());
    REQUIRE(bus.model().transport.tempo_points.size() == 2);
    CHECK(bus.model().transport.tempo_points[0].ramp);
    CHECK(engine.transport().tempo_map().bpm_at(20.0) == Approx(150.0));  // the engine follows the model
    CHECK(call(mcp, "tempo_move_point", {{"from_beat", 16.0}, {"to_beat", 20.0}})["ok"].get<bool>());
    CHECK(call(mcp, "tempo_delete_point", {{"beat", 20.0}})["ok"].get<bool>());
    CHECK(call(mcp, "signature_delete", {{"beat", 8.0}})["ok"].get<bool>());

    const json req{{"jsonrpc", "2.0"}, {"id", 2}, {"method", "resources/read"},
                   {"params", {{"uri", "baccan://project/summary"}}}};
    const std::string text = mcp.handle_jsonrpc_message(req.dump());
    CHECK(text.find("tempo_points") != std::string::npos);
    CHECK(text.find("signature_points") != std::string::npos);
}
