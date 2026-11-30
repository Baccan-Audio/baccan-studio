// The preset player over MCP (docs/PLAYER.md): listing, loading, credits, presets, parameters.

#include "player_test_utils.hpp"

#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <string>

using nlohmann::json;
using namespace baccan;
using baccan::test::TempDir;
using Catch::Approx;

namespace {

struct Studio {
    TempDir dir{"mcp-player"};
    audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    ai::McpServer mcp{bus, engine};

    Studio() {
        engine.graph().prepare(48000.0, 256);
        bus.set_change_listener([this](const core::ProjectModel& p) { engine.sync_from_project(p); });
        engine.sync_from_project(bus.model());
        std::filesystem::create_directories(dir.path / "sounds");
        test::write_grid_pack(dir.path / "sounds" / "tones");
        test::write_level(dir.path / "sounds" / "Library" / "a.wav", 0.5F, 100);
        test::write_text(dir.path / "sounds" / "Library" / "Soft Tone.sfz", "<region> sample=a.wav cutoff=300\n");
        test::write_text(dir.path / "sounds" / "broken" / "pack.json", R"({"format":1})");
        mcp.set_sound_folders([this] { return std::vector<std::filesystem::path>{dir.path / "sounds"}; });
    }
    json rpc(const std::string& method, const json& params) {
        const json req{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}};
        return json::parse(mcp.handle_jsonrpc_message(req.dump()));
    }
    json call(const std::string& tool, const json& args) {
        return rpc("tools/call", {{"name", tool}, {"arguments", args}})["result"]["structuredContent"];
    }
    json resource(const std::string& uri) {
        return json::parse(rpc("resources/read", {{"uri", uri}})["result"]["contents"][0]["text"].get<std::string>());
    }
};

} // namespace

TEST_CASE("MCP player: list, load, credits, presets and parameters", "[mcp][player]") {
    Studio s;
    const auto list = s.call("player_library", json::object());
    REQUIRE(list["ok"] == true);
    CHECK(list["count"] == 3);
    REQUIRE(list["refused"].size() == 1U);
    CHECK(list["refused"][0]["reason"].get<std::string>().find("id") != std::string::npos);
    CHECK(s.call("player_library", {{"query", "soft"}})["count"] == 1);

    const auto loaded = s.call("player_load", {{"name", "Grid"}});
    REQUIRE(loaded["ok"] == true);
    CHECK(loaded["state"] == "done");
    CHECK(loaded["zones"] == 4);
    CHECK(loaded["sound"]["authors"][0] == "Ada Example");
    CHECK(loaded["sound"]["licence"] == "CC0-1.0");
    CHECK(loaded["sound"]["requests"][0] == "Please say where the tones come from.");
    const std::uint32_t track = loaded["track_id"].get<std::uint32_t>();
    const std::uint32_t instance = loaded["instance_id"].get<std::uint32_t>();

    const auto credits = s.resource("baccan://player/credits")["players"][0];
    REQUIRE(credits["samples"].size() == 4U);
    for (const auto& sample : credits["samples"]) {
        CHECK(sample["author"] == "Ada Example");
        CHECK(sample["source"] == "https://example.org/tones (version abc123)");
        CHECK(sample["licence"] == "CC0-1.0");
    }

    // Invariant 7: self-describing parameters, set by slug through the CommandBus.
    const auto params = s.resource("baccan://plugins/" + std::to_string(instance) + "/parameters");
    const std::string text = params.dump();
    for (const char* word : {"velocity_to_tone", "contour_time", "release", "As Recorded"}) {
        CHECK(text.find(word) != std::string::npos);
    }
    CHECK(s.resource("baccan://plugins/catalog").dump().find("baccan.player") != std::string::npos);
    const std::size_t steps = s.bus.undo_count();
    CHECK(s.call("plugin_set_param", {{"instance_id", instance}, {"param_name", "velocity_to_tone"},
                                      {"normalized_value", 0.5}})["ok"] == true);
    CHECK(s.bus.undo_count() == steps + 1);
    const auto value = [&](std::uint32_t id) {
        return s.bus.model().find_track(track)->instrument->params[id].second;
    };
    CHECK(value(12) == Approx(0.5F));
    CHECK(s.call("player_load_preset", {{"track_id", track}, {"name", "dark"}})["ok"] == true);
    CHECK(value(7) == Approx(0.4F));
    CHECK(value(12) == 0.0F);
    CHECK(s.call("plugin_load_preset", {{"instance_id", instance}, {"preset_name", "Swell Pad"}})["ok"] == true);
    CHECK(value(4) == Approx(0.46F));
    CHECK(s.bus.undo());
    CHECK(value(7) == Approx(0.4F));

    // Another instrument on the same track, by path.
    const auto sfz = s.call("player_load", {{"track_id", track},
                                            {"path", (s.dir.path / "sounds" / "Library" / "Soft Tone.sfz").string()}});
    REQUIRE(sfz["ok"] == true);
    CHECK(sfz["sound"]["format"] == "sfz");
    CHECK(sfz["sound"]["authors"].empty());
    CHECK(sfz["sound"]["not_reproduced"][0].get<std::string>().find("cutoff") != std::string::npos);
    CHECK(s.call("player_status", json::object())["state"] == "done");
}

TEST_CASE("MCP player: bad requests change nothing", "[mcp][player]") {
    Studio s;
    const std::size_t steps = s.bus.undo_count();
    CHECK(s.call("player_load", json::object())["ok"] == false);
    CHECK(s.call("player_load", {{"name", "Grid"}, {"path", "/x.sfz"}})["ok"] == false);
    CHECK(s.call("player_load", {{"name", "nothing like it"}})["ok"] == false);
    CHECK(s.call("player_load", {{"name", "i"}})["candidates"].size() >= 2U);
    CHECK(s.call("player_load", {{"name", 3}})["ok"] == false);
    CHECK(s.call("player_load", {{"path", (s.dir.path / "sounds" / "tones").string()}})["ok"] == false);
    CHECK(s.call("player_load", {{"path", (s.dir.path / "sounds" / "broken").string()},
                                 {"instrument_id", "x"}})["ok"] == false);
    CHECK(s.call("player_load", {{"name", "Grid"}, {"track_id", 999}})["ok"] == false);
    CHECK(s.call("player_load", {{"name", "Grid"}, {"track_id", -1}})["ok"] == false);
    CHECK(s.call("player_load_preset", {{"track_id", 999}, {"name", "Dark"}})["ok"] == false);
    CHECK(s.call("player_open_editor", {{"track_id", 999}})["ok"] == false);
    CHECK(s.call("player_nonsense", json::object())["ok"] == false);
    CHECK(s.bus.undo_count() == steps);
}
