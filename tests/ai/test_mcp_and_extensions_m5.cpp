#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "extensions/extension_manager.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <cstdlib>
#include <filesystem>
#include <string>

namespace {

std::filesystem::path hello_ext_so_path() {
#if defined(BACCAN_HELLO_EXT_SO)
    return {BACCAN_HELLO_EXT_SO};
#else
    return std::filesystem::current_path() / "hello_baccan_ext.so";
#endif
}

std::filesystem::path mcp_client_script_path() {
#if defined(BACCAN_MCP_CLIENT_SCRIPT)
    return {BACCAN_MCP_CLIENT_SCRIPT};
#else
    return std::filesystem::current_path() / "tools/test_mcp_client.py";
#endif
}

} // namespace

TEST_CASE("McpServer JSON-RPC 2.0 resources and tools mutate ProjectModel via CommandBus with full Undo/Redo",
          "[mcp][m5]") {
    baccan::audio::AudioEngine engine;
    baccan::core::CommandBus   bus(baccan::core::make_first_playable_demo_project());
    bus.set_change_listener([&engine](const baccan::core::ProjectModel& p) {
        engine.sync_from_project(p);
    });
    engine.sync_from_project(bus.model());

    baccan::ai::McpServer mcp(bus, engine);
    const std::size_t initial_tracks = bus.model().tracks.size();

    // 1. Create an Instrument Track via MCP
    const auto create_resp = nlohmann::json::parse(mcp.handle_jsonrpc_message(
        R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"track_create","arguments":{"name":"MCP Lead","kind":"instrument"}}})"));
    const std::uint32_t new_tid =
        create_resp["result"]["structuredContent"]["track_id"].get<std::uint32_t>();
    REQUIRE(new_tid > 0U);
    CHECK(bus.model().tracks.size() == initial_tracks + 1U);

    // 2. Create a MIDI clip with chord notes on the new track
    const std::string clip_req =
        R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"clip_create_midi","arguments":{"track_id":)" +
        std::to_string(new_tid) +
        R"(,"start_beat":0.0,"length_beats":4.0,"notes_array":[{"pitch":60,"velocity":100,"start_beat":0.0,"length_beats":2.0},{"pitch":64,"velocity":95,"start_beat":0.0,"length_beats":2.0},{"pitch":67,"velocity":90,"start_beat":0.0,"length_beats":2.0}]}}})";
    const auto clip_resp = nlohmann::json::parse(mcp.handle_jsonrpc_message(clip_req));
    CHECK(clip_resp["result"]["structuredContent"]["ok"].get<bool>());

    // 3. Read baccan://tracks/{id} resource
    const std::string read_track_req =
        R"({"jsonrpc":"2.0","id":3,"method":"resources/read","params":{"uri":"baccan://tracks/)" +
        std::to_string(new_tid) + R"("}})";
    const auto track_res = nlohmann::json::parse(mcp.handle_jsonrpc_message(read_track_req));
    const auto track_payload =
        nlohmann::json::parse(track_res["result"]["contents"][0]["text"].get<std::string>());
    CHECK(track_payload["name"] == "MCP Lead");
    REQUIRE(track_payload["clips"].size() == 1U);
    CHECK(track_payload["clips"][0]["notes"].size() == 3U);

    // 4. Undo both AI actions via CommandBus
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.model().tracks.size() == initial_tracks);
}

TEST_CASE("Python tools/test_mcp_client.py drives McpServer over Unix domain socket end-to-end",
          "[mcp][m5]") {
    baccan::audio::AudioEngine engine;
    baccan::core::CommandBus   bus(baccan::core::make_first_playable_demo_project());
    bus.set_change_listener([&engine](const baccan::core::ProjectModel& p) {
        engine.sync_from_project(p);
    });
    engine.sync_from_project(bus.model());

    baccan::ai::McpServer mcp(bus, engine);
    const auto sock_path = std::filesystem::temp_directory_path() / "baccan_m5_test_mcp.sock";
    REQUIRE(mcp.start_unix_socket_server(sock_path));

    const auto script = mcp_client_script_path();
    REQUIRE(std::filesystem::exists(script));

    const std::string cmd =
        "python3 \"" + script.string() + "\" --socket \"" + sock_path.string() + "\"";
    const int rc = std::system(cmd.c_str());
    CHECK(rc == 0);

    // Verify the Python client left the AI composition active and playback running
    CHECK(engine.transport().is_playing());
    CHECK(bus.model().transport.bpm == Catch::Approx(124.0));
    CHECK(bus.can_undo());

    mcp.stop();
}

TEST_CASE("ExtensionManager loads hello_baccan_ext.so, registers custom panel, and dispatches undoable JSON commands",
          "[extensions][m5]") {
    baccan::audio::AudioEngine engine;
    baccan::core::CommandBus   bus(baccan::core::make_first_playable_demo_project());
    bus.set_change_listener([&engine](const baccan::core::ProjectModel& p) {
        engine.sync_from_project(p);
    });
    engine.sync_from_project(bus.model());

    baccan::ai::McpServer                mcp(bus, engine);
    baccan::extensions::ExtensionManager ext_mgr(mcp);

    const auto so_path = hello_ext_so_path();
    REQUIRE(std::filesystem::exists(so_path));
    REQUIRE(ext_mgr.load_extension_file(so_path));
    CHECK(ext_mgr.loaded_extension_count() == 1U);

    // Verify custom panel registration (SPEC EX-5)
    REQUIRE(ext_mgr.custom_panels().size() == 1U);
    CHECK(ext_mgr.custom_panels()[0].id == "ext.hello_baccan");
    CHECK(ext_mgr.custom_panels()[0].title == "Hello Baccan Extension");
    ext_mgr.render_custom_panel("ext.hello_baccan", nullptr);

    // Verify action registration and JSON command dispatch through CommandBus (SPEC EX-3)
    const std::size_t before_tracks = bus.model().tracks.size();
    REQUIRE(ext_mgr.trigger_action("ext.hello_baccan.create_track"));
    REQUIRE(bus.model().tracks.size() == before_tracks + 1U);

    // Verify extension action is undoable
    REQUIRE(bus.undo());
    CHECK(bus.model().tracks.size() == before_tracks);

    ext_mgr.unload_all();
    CHECK(ext_mgr.loaded_extension_count() == 0U);
}
