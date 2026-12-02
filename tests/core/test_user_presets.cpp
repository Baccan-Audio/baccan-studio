#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "audio/device_presets.hpp"
#include "core/command_bus.hpp"
#include "core/paths.hpp"
#include "core/project_session.hpp"
#include "core/user_presets.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <cstdlib>
#include <filesystem>

using namespace baccan;
using Catch::Approx;
using nlohmann::json;

namespace {

void use_private_data_dir(const char* name) {
    const auto dir = std::filesystem::temp_directory_path() / name;
    std::filesystem::remove_all(dir);
    ::setenv("BACCAN_DATA_DIR", dir.string().c_str(), 1);
}

json call(ai::McpServer& mcp, const std::string& tool, const json& args) {
    const json req{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
                   {"params", {{"name", tool}, {"arguments", args}}}};
    return json::parse(mcp.handle_jsonrpc_message(req.dump()))["result"]["structuredContent"];
}

} // namespace

TEST_CASE("Tests run away from the user's folders", "[core][isolation]") {
    // tests/isolated_user_dirs.cpp: also when this binary is started by hand.
    const std::string temp = std::filesystem::temp_directory_path().string();
    CHECK(core::config_dir().string().starts_with(temp));
    CHECK(core::user_presets_root().string().starts_with(temp));
}

TEST_CASE("User preset files: save, list, find, load, delete", "[m22][presets]") {
    use_private_data_dir("baccan_presets_files_test");
    core::UserPresetData p;
    p.plugin_id = "vst3.ABC/123";            // odd characters stay safe on disk
    p.name = "Warm Pad / v2";
    p.params = {{0, 0.25F}, {3, 0.75F}};
    p.state_b64 = "AAEC";
    std::string err;
    const auto file = core::save_user_preset(p, &err);
    REQUIRE_FALSE(file.empty());
    CHECK(file.string().find("presets") != std::string::npos);
    CHECK(file.string().find(core::data_dir().string()) == 0);

    p.name = "Bright";
    REQUIRE_FALSE(core::save_user_preset(p).empty());
    const auto list = core::list_user_presets(p.plugin_id);
    REQUIRE(list.size() == 2);
    CHECK(list[0].name == "Bright");          // sorted by name
    CHECK(list[1].name == "Warm Pad / v2");
    CHECK(core::list_user_presets("other.plugin").empty());

    CHECK(core::find_user_preset(p.plugin_id, "warm pad / v2") == file);
    core::UserPresetData back;
    REQUIRE(core::load_user_preset(file, back, &err));
    CHECK(back.name == "Warm Pad / v2");
    CHECK(back.state_b64 == "AAEC");
    REQUIRE(back.params.size() == 2);
    CHECK(back.params[1].second == Approx(0.75F));

    // overwriting keeps one entry; deleting removes it
    p.name = "Bright";
    p.params = {{0, 0.5F}};
    REQUIRE_FALSE(core::save_user_preset(p).empty());
    CHECK(core::list_user_presets(p.plugin_id).size() == 2);
    REQUIRE(core::delete_user_preset(file));
    CHECK(core::list_user_presets(p.plugin_id).size() == 1);

    core::UserPresetData bad;
    CHECK_FALSE(core::load_user_preset(std::filesystem::temp_directory_path() / "nope.json", bad));
    p.name = "";
    CHECK(core::save_user_preset(p).empty());
}

TEST_CASE("User presets restore the parameters of a built-in device (undoable)", "[m22][presets]") {
    use_private_data_dir("baccan_presets_dev_test");
    audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    bus.set_change_listener([&engine](const core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());
    ai::McpServer mcp(bus, engine);
    const std::uint32_t track = bus.model().tracks.front().track_id;

    // Tweak two parameters, save as a preset, change them again, load the preset back.
    REQUIRE(bus.set_device_param(track, -1, 3, 0.9F));
    REQUIRE(bus.set_device_param(track, -1, 4, 0.1F));
    const auto saved = call(mcp, "plugin_save_preset", {{"track_id", track}, {"slot_index", -1}, {"name", "My Lead"}});
    REQUIRE(saved["ok"].get<bool>());
    REQUIRE(bus.set_device_param(track, -1, 3, 0.2F));

    const auto listed = call(mcp, "plugin_list_presets", {{"track_id", track}, {"slot_index", -1}});
    REQUIRE(listed["ok"].get<bool>());
    CHECK(listed["user"].size() == 1);
    CHECK(listed["user"][0]["name"] == "My Lead");
    CHECK(listed["factory"].size() >= 1);        // the synth keeps its factory presets

    const auto loaded = call(mcp, "plugin_load_preset", {{"track_id", track}, {"slot_index", -1}, {"preset_name", "my lead"}});
    REQUIRE(loaded["ok"].get<bool>());
    CHECK(loaded["user_preset"].get<bool>());
    const auto value = [&](std::uint32_t id) {
        for (const auto& [pid, v] : bus.model().find_track(track)->instrument->params) {
            if (pid == id) {
                return v;
            }
        }
        return -1.0F;
    };
    CHECK(value(3) == Approx(0.9F).margin(1e-4));
    CHECK(value(4) == Approx(0.1F).margin(1e-4));
    REQUIRE(bus.undo());                          // loading was one undo step
    CHECK(value(3) == Approx(0.2F).margin(1e-4));

    CHECK(call(mcp, "plugin_delete_preset", {{"track_id", track}, {"slot_index", -1}, {"name", "My Lead"}})["ok"].get<bool>());
    CHECK(call(mcp, "plugin_list_presets", {{"track_id", track}, {"slot_index", -1}})["user"].empty());
}
