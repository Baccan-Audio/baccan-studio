// MCP surface of the drum pad samples (ROADMAP M29).

#include "pad_sample_test_utils.hpp"

#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <string>

using nlohmann::json;
using baccan::test::TempDir;
using Catch::Approx;

namespace {

json rpc(baccan::ai::McpServer& mcp, const std::string& method, const json& params) {
    const json req{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}};
    return json::parse(mcp.handle_jsonrpc_message(req.dump()));
}

json call(baccan::ai::McpServer& mcp, const std::string& tool, const json& args) {
    return rpc(mcp, "tools/call", {{"name", tool}, {"arguments", args}})["result"]["structuredContent"];
}

json read(baccan::ai::McpServer& mcp, const std::string& uri) {
    return json::parse(rpc(mcp, "resources/read", {{"uri", uri}})["result"]["contents"][0]["text"]
                           .get<std::string>());
}

} // namespace

TEST_CASE("MCP drum pads: set, list, clear and undo", "[mcp][pads]") {
    TempDir dir("mcp");
    const auto wav = baccan::test::write_float_wav(dir.path / "boom.wav",
                                                   *baccan::test::sine_sample(4800));
    baccan::audio::AudioEngine engine;
    baccan::core::CommandBus bus(baccan::core::make_empty_project());
    bus.set_change_listener([&engine](const baccan::core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());
    baccan::ai::McpServer mcp(bus, engine);
    const std::uint32_t synth = bus.model().tracks.front().track_id;
    const std::uint32_t drums = bus.create_track(baccan::core::TrackCategory::Instrument, "Drums",
                                                 0xE0A030FF, "baccan.drums");

    const auto tools = rpc(mcp, "tools/list", json::object());
    std::string names;
    for (const auto& t : tools["result"]["tools"]) {
        names += t["name"].get<std::string>() + " ";
    }
    CHECK(names.find("drums_set_pad_sample") != std::string::npos);
    CHECK(names.find("drums_clear_pad_sample") != std::string::npos);
    CHECK(rpc(mcp, "resources/list", json::object()).dump().find("baccan://drums/pads") != std::string::npos);

    auto pads = read(mcp, "baccan://drums/pads");
    REQUIRE(pads["drum_machines"].size() == 1U);
    CHECK(pads["drum_machines"][0]["track_id"] == drums);
    REQUIRE(pads["drum_machines"][0]["pads"].size() == 16U);
    CHECK(pads["drum_machines"][0]["pads"][6]["name"] == "Closed Hat");
    CHECK(pads["drum_machines"][0]["pads"][6]["midi_note"] == 42);
    CHECK(pads["drum_machines"][0]["pads"][6]["sample"].is_null());
    CHECK(pads["drum_machines"][0]["pads"][0]["sample_params"].size() == 4U);

    // A pad by index, by MIDI note and by name.
    const std::size_t steps = bus.undo_count();
    const auto set = call(mcp, "drums_set_pad_sample",
                          {{"track_id", drums}, {"pad", 0}, {"audio_path", wav.string()}, {"normalize", true}});
    REQUIRE(set["ok"].get<bool>());
    CHECK(set["pad"]["sample"]["file_name"] == "boom.wav");
    CHECK(set["pad"]["sample"]["missing"] == false);
    CHECK(set["pad"]["sample"]["processing"]["normalize"] == true);
    CHECK(set["pad"]["sample"]["processing"]["fade"] == false);
    CHECK(set["pad"]["sample"]["duration_s"].get<double>() == Approx(0.1));
    CHECK(bus.undo_count() == steps + 1);
    REQUIRE(call(mcp, "drums_set_pad_sample",
                 {{"track_id", drums}, {"pad", 38}, {"audio_path", wav.string()}})["ok"].get<bool>());
    REQUIRE(call(mcp, "drums_set_pad_sample",
                 {{"track_id", drums}, {"pad", "closed_hat"}, {"audio_path", wav.string()}})["ok"].get<bool>());
    const auto* instrument = &*bus.model().find_track(drums)->instrument;
    CHECK(instrument->find_sample(2) != nullptr); // note 38
    CHECK(instrument->find_sample(6) != nullptr);
    CHECK(engine.graph().find_strip(drums)->instrument()->sample_slot(0) != nullptr);

    pads = read(mcp, "baccan://drums/pads");
    CHECK(pads["drum_machines"][0]["pads"][0]["sample"]["audio_path"].get<std::string>() ==
          std::filesystem::weakly_canonical(wav).string());

    // Errors leave no undo step.
    const std::size_t before_errors = bus.undo_count();
    const auto bad = [&](const json& args, const char* tool = "drums_set_pad_sample") {
        const auto res = call(mcp, tool, args);
        CHECK_FALSE(res["ok"].get<bool>());
        CHECK_FALSE(res["error"].get<std::string>().empty());
    };
    bad({{"track_id", drums}, {"pad", 0}, {"audio_path", (dir.path / "nope.wav").string()}});
    bad({{"track_id", drums}, {"pad", 16}, {"audio_path", wav.string()}});
    bad({{"track_id", drums}, {"pad", "tambourine"}, {"audio_path", wav.string()}});
    bad({{"track_id", drums}, {"pad", 0.5}, {"audio_path", wav.string()}});
    bad({{"track_id", drums}, {"audio_path", wav.string()}});
    bad({{"track_id", drums}, {"pad", 0}});
    bad({{"track_id", drums}, {"pad", 0}, {"audio_path", 7}});
    bad({{"track_id", synth}, {"pad", 0}, {"audio_path", wav.string()}});
    bad({{"track_id", 999}, {"pad", 0}, {"audio_path", wav.string()}});
    bad({{"pad", 0}, {"audio_path", wav.string()}});
    bad({{"track_id", drums}, {"pad", 15}}, "drums_clear_pad_sample");
    CHECK(bus.undo_count() == before_errors);

    // Pad parameters by name, and a factory kit leaves them alone.
    REQUIRE(call(mcp, "plugin_set_param",
                 {{"track_id", drums}, {"slot_role", "instrument"}, {"param_name", "kick_sample_tune"},
                  {"normalized_value", 0.75}})["ok"].get<bool>());
    REQUIRE(call(mcp, "plugin_load_preset",
                 {{"track_id", drums}, {"slot_role", "instrument"}, {"preset_index", 1}})["ok"].get<bool>());
    auto* device = engine.graph().find_strip(drums)->instrument();
    CHECK(device->get_param_normalized(21) == 0.75F);
    CHECK(device->get_param_normalized(0) == 0.42F); // the kit did load
    CHECK(device->sample_slot(0) != nullptr);

    const auto clear = call(mcp, "drums_clear_pad_sample", {{"track_id", drums}, {"pad", "Kick"}});
    REQUIRE(clear["ok"].get<bool>());
    CHECK(clear["pad"]["sample"].is_null());
    CHECK(device->sample_slot(0) == nullptr);
    REQUIRE(call(mcp, "command_undo", json::object())["ok"].get<bool>());
    CHECK(device->sample_slot(0) != nullptr);

    REQUIRE(bus.create_midi_clip(drums, "beat", 0.0, 4.0) != 0); // only tracks with clips freeze
    REQUIRE(bus.freeze_track(drums, {}));
    const auto frozen = call(mcp, "drums_set_pad_sample",
                             {{"track_id", drums}, {"pad", 1}, {"audio_path", wav.string()}});
    CHECK_FALSE(frozen["ok"].get<bool>());
    CHECK(frozen["error"].get<std::string>().find("frozen") != std::string::npos);
}
