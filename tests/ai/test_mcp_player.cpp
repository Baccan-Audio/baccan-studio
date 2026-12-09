// The preset player over MCP (docs/PLAYER.md): listing, loading, credits, presets, parameters.

#include "player_test_utils.hpp"

#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "core/job_registry.hpp"
#include "core/project_session.hpp"
#include "core/sound_setup.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <chrono>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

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

// ---- Verified sound libraries (player_sound_*) -------------------------------------------------

namespace {

json wait_for_install(Studio& s) {
    for (int i = 0; i < 300; ++i) {
        json status = s.call("player_sound_status", json::object());
        if (status["state"] != "running") {
            return status;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    FAIL("the install did not end");
    return {};
}

} // namespace

TEST_CASE("MCP player: a verified sound library installs from a local archive, with consent",
          "[mcp][player][setup]") {
    namespace fs = std::filesystem;
    Studio s;
    const test::SoundDownloadFixture f = test::write_sound_download_fixture(s.dir.path);
    json broken = f.library;
    broken["id"] = "tampered";
    broken["folder"] = "Tampered Library";
    broken["sha256"] = std::string(64, '0');
    const fs::path manifest = test::write_text(
        s.dir.path / "downloads.json", json{{"format", 1}, {"libraries", {f.library, broken}}}.dump());
    const fs::path packs = s.dir.path / "data" / "packs";
    core::SoundSetup setup;
    setup.set_files(fs::path(BACCAN_SOURCE_DIR) / "tools" / "setup_baciccia.py", manifest);
    setup.set_packs_dir(packs);
    s.mcp.set_sound_setup(&setup);

    json listed = s.call("player_sound_downloads", json::object());
    REQUIRE(listed["ok"] == true);
    REQUIRE(listed["libraries"].size() == 2U);
    CHECK(listed["libraries"][0]["state"] == "available");
    CHECK(listed["libraries"][0]["authors"][0] == "Fixture Author");
    CHECK(listed["packs_folder"] == packs.string());

    // Nothing happens without consent, for an unknown library or with nothing to cancel.
    json refused = s.call("player_sound_install", {{"library_id", "fixture"}});
    CHECK(refused["ok"] == false);
    CHECK(refused["error"].get<std::string>().find("consent") != std::string::npos);
    refused = s.call("player_sound_install", {{"library_id", "nothing"}, {"consent", true}});
    CHECK(refused["error"].get<std::string>().find("available: fixture, tampered") != std::string::npos);
    CHECK(s.call("player_sound_cancel", json::object())["ok"] == false);
    CHECK_FALSE(fs::exists(packs));

    json started = s.call("player_sound_install",
                          {{"library_id", "fixture"}, {"consent", true}, {"archive", f.zip.string()}});
    REQUIRE(started["ok"] == true);
    json done = wait_for_install(s);
    INFO(done.dump());
    REQUIRE(done["state"] == "done");
    CHECK(done["already_installed"] == false);
    CHECK(setup.installed_count() == 1U);
    CHECK(fs::is_regular_file(packs / "Fixture Library" / "test.sfz"));
    const json credits = json::parse(std::ifstream(packs / "Fixture Library" / "credits.json"));
    CHECK(credits["licence"] == "CC0-1.0");
    CHECK(s.call("player_sound_downloads", json::object())["libraries"][0]["state"] == "installed");
    const json library = s.call("player_library", {{"folder", packs.string()}});
    CHECK(library["count"] == 1);

    // Installing again changes nothing and says so.
    const json again = s.call("player_sound_install", {{"library_id", "fixture"}, {"consent", true}});
    CHECK(again["ok"] == true);
    CHECK(again["already_installed"] == true);
    CHECK(setup.installed_count() == 1U);

    // An archive that is not the published one is refused, and leaves nothing behind.
    REQUIRE(s.call("player_sound_install", {{"library_id", "tampered"}, {"consent", true}, {"archive", f.zip.string()}})
                ["ok"] == true);
    const json failed = wait_for_install(s);
    CHECK(failed["state"] == "failed");
    CHECK(failed["message"].get<std::string>().find("SHA-256") != std::string::npos);
    std::vector<std::string> left;
    for (const auto& entry : fs::directory_iterator(packs)) {
        left.push_back(entry.path().filename().string());
    }
    CHECK(left == std::vector<std::string>{"Fixture Library"});

    // A folder of the same name that the setup did not make is left alone.
    fs::create_directories(packs / "Tampered Library");
    CHECK(s.call("player_sound_downloads", json::object())["libraries"][1]["state"] == "conflict");
    CHECK(s.call("player_sound_install", {{"library_id", "tampered"}, {"consent", true}})["error"]
              .get<std::string>()
              .find("left untouched") != std::string::npos);
}

TEST_CASE("MCP player: a running sound install is cancelled and tells why", "[mcp][player][setup]") {
    namespace fs = std::filesystem;
    Studio s;
    const test::SoundDownloadFixture f = test::write_sound_download_fixture(s.dir.path);
    const fs::path manifest =
        test::write_text(s.dir.path / "downloads.json", json{{"format", 1}, {"libraries", {f.library}}}.dump());
    // Stands in for a slow download: reports progress, then waits until it is interrupted.
    const fs::path slow = test::write_text(s.dir.path / "slow_setup.py",
                                           "import sys, time\n"
                                           "try:\n"
                                           "    print('progress download 10 100', flush=True)\n"
                                           "    time.sleep(60)\n"
                                           "except KeyboardInterrupt:\n"
                                           "    print('Installation cancelled.', file=sys.stderr)\n"
                                           "    sys.exit(130)\n");
    core::SoundSetup setup;
    setup.set_files(slow, manifest);
    setup.set_packs_dir(s.dir.path / "data" / "packs");
    s.mcp.set_sound_setup(&setup);

    REQUIRE(s.call("player_sound_install", {{"library_id", "fixture"}, {"consent", true}})["ok"] == true);
    json running;
    for (int i = 0; i < 200; ++i) {
        running = s.call("player_sound_status", json::object());
        if (running["phase"] == "download") {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    CHECK(running["bytes"] == 10);
    const json busy = s.call("player_sound_install", {{"library_id", "fixture"}, {"consent", true}});
    CHECK(busy["error"].get<std::string>().find("Another sound library") != std::string::npos);
    const auto asked = std::chrono::steady_clock::now();
    REQUIRE(s.call("player_sound_cancel", json::object())["ok"] == true);
    const json ended = wait_for_install(s);
    CHECK(ended["state"] == "cancelled");
    CHECK(std::chrono::steady_clock::now() - asked < std::chrono::seconds(5)); // interrupted, not killed
    CHECK(setup.installed_count() == 0U);

    // The activity indicator and activity_cancel reach the same install.
    REQUIRE(s.call("player_sound_install", {{"library_id", "fixture"}, {"consent", true}})["ok"] == true);
    std::uint64_t job = 0;
    for (int i = 0; i < 200 && job == 0; ++i) {
        for (const core::JobRegistry::Info& info : core::JobRegistry::global().snapshot(true)) {
            if (info.kind == "sound_install" && info.state == core::JobRegistry::State::Running && info.cancellable) {
                job = info.id;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(job != 0);
    for (int i = 0; i < 200 && s.call("player_sound_status", json::object())["phase"] != "download"; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    const json via_activity = s.call("activity_cancel", {{"id", job}});
    INFO(via_activity.dump());
    CHECK(via_activity["ok"] == true);
    CHECK(wait_for_install(s)["state"] == "cancelled");
}
