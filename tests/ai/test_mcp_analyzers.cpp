// M26 analyzers through MCP: catalog, parameters by name, presets, the meter's reset, freeze, the
// editor tool and undo, all through the CommandBus.
#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "baccan_fx/analyzers.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <string>
#include <vector>

using namespace baccan;
using Catch::Approx;
using nlohmann::json;

namespace {

json call(ai::McpServer& mcp, const std::string& tool, const json& args) {
    const json req{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
                   {"params", {{"name", tool}, {"arguments", args}}}};
    return json::parse(mcp.handle_jsonrpc_message(req.dump()))["result"]["structuredContent"];
}

json read(ai::McpServer& mcp, const std::string& uri) {
    const json req{{"jsonrpc", "2.0"}, {"id", 2}, {"method", "resources/read"}, {"params", {{"uri", uri}}}};
    const json res = json::parse(mcp.handle_jsonrpc_message(req.dump()));
    return json::parse(res["result"]["contents"][0]["text"].get<std::string>());
}

float stored(const core::CommandBus& bus, std::uint32_t track, std::size_t slot, std::uint32_t param, float fallback) {
    const core::TrackModel* t = bus.model().find_track(track);
    if (t == nullptr || !t->inserts[slot].has_value()) {
        return fallback;
    }
    for (const auto& [id, value] : t->inserts[slot]->params) {
        if (id == param) {
            return value;
        }
    }
    return fallback;
}

} // namespace

TEST_CASE("MCP: the analyzers are in the catalog and controllable by name", "[m26][analyzer][mcp]") {
    audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    bus.set_change_listener([&engine](const core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());
    ai::McpServer mcp(bus, engine);
    const std::uint32_t track = bus.model().tracks.front().track_id;

    const json catalog = read(mcp, "baccan://plugins/catalog");
    for (const char* id : {"baccan.spectrum", "baccan.scope", "baccan.vectorscope", "baccan.meter", "baccan.visualizer"}) {
        INFO(id);
        int found = 0;
        for (const auto& p : catalog["plugins"]) {
            if (p["plugin_id"] == id) {
                ++found;
                CHECK(p["is_first_party"].get<bool>());
                CHECK(p["parameter_count"].get<int>() >= 5);
                CHECK(p["preset_count"].get<int>() >= 4);
                for (const auto& param : p["parameters"]) {
                    CHECK_FALSE(param["slug"].get<std::string>().empty());
                    CHECK_FALSE(param["default_display"].get<std::string>().empty());
                }
            }
        }
        CHECK(found == 1);
    }

    const json loaded = call(mcp, "plugin_load", {{"track_id", track}, {"slot_role", "insert_fx"}, {"slot_index", 0},
                                                  {"plugin_id", "baccan.meter"}});
    REQUIRE(loaded["ok"].get<bool>());
    REQUIRE(call(mcp, "plugin_load", {{"track_id", track}, {"slot_role", "insert_fx"}, {"slot_index", 1},
                                      {"plugin_id", "baccan.vectorscope"}})["ok"]
                .get<bool>());
    REQUIRE(call(mcp, "plugin_load", {{"track_id", track}, {"slot_role", "insert_fx"}, {"slot_index", 2},
                                      {"plugin_id", "baccan.scope"}})["ok"]
                .get<bool>());
    const auto* strip = engine.graph().find_strip(track);
    REQUIRE(strip != nullptr);
    auto* meter = dynamic_cast<const fx::BaccanMeter*>(strip->insert(0));
    REQUIRE(meter != nullptr);

    // by slug, by name, by preset
    const json hold = call(mcp, "plugin_set_param", {{"track_id", track}, {"slot_index", 0},
                                                     {"param_name", "peak_hold"}, {"normalized_value", 1.0}});
    REQUIRE(hold["ok"].get<bool>());
    CHECK(hold["display"] == "Infinite");
    CHECK(stored(bus, track, 0, fx::BaccanMeter::PeakHold, -1.0F) == 1.0F);
    const json window = call(mcp, "plugin_set_param", {{"track_id", track}, {"slot_index", 1},
                                                       {"param_name", "Window"}, {"normalized_value", 1.0}});
    CHECK(window["display"] == "3000 ms");
    const json preset = call(mcp, "plugin_load_preset",
                             {{"track_id", track}, {"slot_index", 1}, {"preset_name", "Polar (Fast)"}});
    REQUIRE(preset["ok"].get<bool>());
    CHECK(stored(bus, track, 1, fx::BaccanVectorscope::View, -1.0F) == 1.0F);
    const json freeze = call(mcp, "plugin_set_param", {{"track_id", track}, {"slot_index", 2},
                                                       {"param_name", "freeze"}, {"normalized_value", 1.0}});
    CHECK(freeze["display"] == "Frozen");
    REQUIRE(bus.undo());
    CHECK(strip->insert(2)->get_param_normalized(fx::BaccanScope::Freeze) == 0.0F);

    // the meter's reset: flipping the parameter starts a new measurement
    const std::uint32_t epoch = meter->analyzer_settings().reset_epoch;
    REQUIRE(call(mcp, "plugin_set_param", {{"track_id", track}, {"slot_index", 0}, {"param_name", "reset"},
                                           {"normalized_value", 1.0}})["ok"]
                .get<bool>());
    CHECK(meter->analyzer_settings().reset_epoch == epoch + 1);

    const json instance = read(mcp, "baccan://plugins/" + std::to_string(loaded["instance_id"].get<int>()) + "/parameters");
    CHECK(instance["plugin_id"] == "baccan.meter");
    CHECK(instance["parameters"].size() == 5);
    CHECK(instance["presets"].size() == 4);
}

TEST_CASE("MCP: plugin_open_editor opens only editors the application can draw", "[m26][analyzer][mcp]") {
    audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    bus.set_change_listener([&engine](const core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());
    ai::McpServer mcp(bus, engine);
    const std::uint32_t track = bus.model().tracks.front().track_id;
    REQUIRE(bus.load_device(track, 1, "baccan.vectorscope"));

    const json no_window = call(mcp, "plugin_open_editor", {{"track_id", track}, {"slot_index", 1}});
    CHECK(no_window["error"] == "No application window in this session");

    struct Request {
        std::uint32_t track;
        int slot;
        bool open;
    };
    std::vector<Request> requests;
    mcp.set_plugin_editor_opener([&requests](std::uint32_t t, int s, bool open) {
        requests.push_back({t, s, open});
        return true;
    });
    const bool modified_before = bus.can_undo();
    const json opened = call(mcp, "plugin_open_editor", {{"track_id", track}, {"slot_index", 1}});
    REQUIRE(opened["ok"].get<bool>());
    CHECK(opened["plugin_id"] == "baccan.vectorscope");
    REQUIRE(call(mcp, "plugin_open_editor", {{"track_id", track}, {"slot_index", 1}, {"open", false}})["ok"].get<bool>());
    REQUIRE(requests.size() == 2);
    CHECK(requests[0].track == track);
    CHECK(requests[0].slot == 1);
    CHECK(requests[0].open);
    CHECK_FALSE(requests[1].open);
    CHECK(bus.can_undo() == modified_before); // showing a window is not a project change

    // the synth has no such editor; an empty slot is not found
    CHECK(call(mcp, "plugin_open_editor", {{"track_id", track}, {"slot_index", -1}}).contains("error"));
    CHECK(call(mcp, "plugin_open_editor", {{"track_id", track}, {"slot_index", 3}}).contains("error"));
    CHECK(requests.size() == 2);

    const json list = json::parse(mcp.handle_jsonrpc_message(
        json{{"jsonrpc", "2.0"}, {"id", 3}, {"method", "tools/list"}}.dump()));
    int listed = 0;
    for (const auto& tool : list["result"]["tools"]) {
        listed += tool["name"] == "plugin_open_editor" ? 1 : 0;
    }
    CHECK(listed == 1);
}
