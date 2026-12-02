// The preset library and the instrument catalogue (docs/AI_LAYER.md, docs/INSTRUMENT_DEFINITIONS.md).
// No third-party plugin or library is needed: the stand-in is the test CLAP synth (it has a state) and
// the libraries are temporary folders of empty files.

#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "core/base64.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"
#include "core/user_presets.hpp"
#include "plugins/instrument_catalog.hpp"
#include "plugins/plugin_scanner.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace baccan;
using Catch::Approx;
using nlohmann::json;
namespace fs = std::filesystem;
namespace catalog = baccan::plugins::catalog;

namespace {

constexpr const char* kSynth = "org.baccan.test.clap_synth";

struct Folder {
    fs::path path;
    explicit Folder(const std::string& tag) {
        path = fs::temp_directory_path() / ("baccan-presets-" + tag + "-" + std::to_string(::getpid()));
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~Folder() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    Folder(const Folder&) = delete;
    Folder& operator=(const Folder&) = delete;
};

void write(const fs::path& file, const std::string& text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

/// The state blob of the test CLAP synth (tests/plugins/dummy_clap_plugin.cpp).
std::string synth_state(double gain, double tone) {
    struct Blob {
        std::uint32_t magic;
        double gain;
        double tone;
        std::uint32_t preset_tag;
    } blob{0x434C4150U, gain, tone, 7U};
    std::vector<std::uint8_t> bytes(sizeof(blob));
    std::memcpy(bytes.data(), &blob, sizeof(blob));
    return core::base64_encode(bytes);
}

bool synth_registered() {
#if defined(BACCAN_TEST_PLUGINS_DIR)
    auto& scanner = plugins::PluginScanner::global();
    if (scanner.find_descriptor(kSynth)) {
        return true;
    }
    for (plugins::PluginDescriptor& d :
         plugins::scan_single_binary_in_process(fs::path(BACCAN_TEST_PLUGINS_DIR) / "test_synth.clap")) {
        scanner.register_descriptor(std::move(d));
    }
    return scanner.find_descriptor(kSynth).has_value();
#else
    return false;
#endif
}

struct Studio {
    Folder dir;
    audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    ai::McpServer mcp{bus, engine};
    catalog::Service instruments;

    explicit Studio(const std::string& tag) : dir(tag) {
        ::setenv("BACCAN_DATA_DIR", (dir.path / "data").c_str(), 1);
        engine.graph().prepare(48000.0, 256);
        bus.set_change_listener([this](const core::ProjectModel& p) { engine.sync_from_project(p); });
        engine.sync_from_project(bus.model());
        mcp.set_instrument_catalog(&instruments);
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
    float param(std::uint32_t instance, std::uint32_t id) {
        const json r = resource("baccan://plugins/" + std::to_string(instance) + "/parameters");
        for (const json& p : r.value("parameters", json::array())) {
            if (p["id"] == id) {
                return p["normalized_value"].get<float>();
            }
        }
        UNSCOPED_INFO("parameters of instance " << instance << ": " << r.dump());
        return -1.0F;
    }
    fs::path presets() const { return dir.path / "data" / "presets"; }
};

} // namespace

TEST_CASE("Preset files: old ones still load, metadata is read without the plugin state", "[presets][library]") {
    Folder dir("files");
    ::setenv("BACCAN_DATA_DIR", (dir.path / "data").c_str(), 1);
    // A file as Baccan wrote it before metadata existed (format 1).
    write(core::user_presets_root() / "builtin.basic_synth" / "Old Bass.json",
          R"({"format":"baccan-preset","format_version":1,"name":"Old Bass","params":[{"id":0,"value":0.5}],)"
          R"("plugin_id":"builtin.basic_synth","state_b64":""})");
    core::UserPresetData old;
    REQUIRE(core::load_user_preset(core::user_presets_root() / "builtin.basic_synth" / "Old Bass.json", old));
    CHECK(old.format_version == 1);
    CHECK(old.meta.empty());
    REQUIRE(core::list_user_presets("builtin.basic_synth").size() == 1U);

    // The header reader stops at the state: what follows it is never read.
    write(core::user_presets_root() / "vst3.X" / "Big.json",
          "{\"format\":\"baccan-preset\",\"format_version\":2,\"meta\":{\"category\":\"Strings\",\"tags\":[\"warm\"]},"
          "\"name\":\"Big\",\"params\":[],\"plugin_id\":\"vst3.X\",\"state_b64\": this is not JSON at all");
    const core::PresetLibraryEntry big = core::read_preset_header(core::user_presets_root() / "vst3.X" / "Big.json");
    CHECK(big.error.empty());
    CHECK(big.id == "vst3.X/Big");
    CHECK(big.meta.category == "Strings");
    CHECK(big.meta.tags == std::vector<std::string>{"warm"});

    // Saving with metadata, then changing it, keeps the state.
    core::UserPresetData p;
    p.name = "Pad";
    p.plugin_id = "clap.pad";
    p.state_b64 = std::string(3'000'000, 'A'); // a large state
    p.meta.instrument = "Pad";
    p.meta.range_low = 36;
    p.meta.range_high = 96;
    p.meta.keyswitches = {{24, "Legato"}};
    const fs::path file = core::save_user_preset(p);
    REQUIRE_FALSE(file.empty());
    core::PresetMeta changed = p.meta;
    changed.description = "soft";
    REQUIRE(core::update_user_preset_meta(file, changed));
    core::UserPresetData back;
    REQUIRE(core::load_user_preset(file, back));
    CHECK(back.state_b64.size() == p.state_b64.size());
    CHECK(back.meta.description == "soft");
    CHECK(back.meta.keyswitches.front().name == "Legato");
    CHECK(back.format_version == core::UserPresetData::kFormatVersion);

    const auto library = core::scan_preset_library();
    CHECK(library.size() == 3U);
    CHECK(core::preset_file_for_id("../etc/passwd").empty());
    CHECK(core::preset_file_for_id("clap.pad/Pad") == file);

    core::PresetMeta strict;
    std::string why;
    CHECK_FALSE(core::preset_meta_from_json(json{{"colour", "red"}}, strict, &why, true));
    CHECK(why.find("colour") != std::string::npos);
    CHECK_FALSE(core::preset_meta_from_json(json{{"range_low", 200}}, strict, &why, true));
    CHECK_FALSE(core::preset_meta_from_json(json{{"range_low", 80}, {"range_high", 40}}, strict, &why, true));
}

TEST_CASE("Preset library: list across plugins, apply in one step, info, delete", "[mcp][presets]") {
    if (!synth_registered()) {
        SKIP("the test CLAP synth was not built");
    }
    Studio s("library");
    // A preset of the stand-in plugin holding only its state: gain 0.25, tone 0.75.
    core::UserPresetData violins;
    violins.name = "Test Violins";
    violins.plugin_id = kSynth;
    violins.state_b64 = synth_state(0.25, 0.75);
    violins.meta.instrument = "Violins";
    violins.meta.articulation = "Spiccato";
    violins.meta.category = "Strings";
    violins.meta.tags = {"short"};
    REQUIRE_FALSE(core::save_user_preset(violins).empty());
    core::UserPresetData gone = violins;
    gone.name = "Elsewhere";
    gone.plugin_id = "com.example.not-installed";
    gone.meta.plugin_name = "Some Sampler";
    gone.meta.instrument = "Cello";
    gone.meta.articulation = "Legato";
    REQUIRE_FALSE(core::save_user_preset(gone).empty());
    write(s.presets() / "broken" / "junk.json", "not json");

    const json all = s.call("preset_library", json::object());
    REQUIRE(all["ok"] == true);
    CHECK(all["total"] == 2);
    REQUIRE(all["unreadable"].size() == 1U);
    const json found = s.call("preset_library", {{"query", "violins spiccato"}});
    REQUIRE(found["count"] == 1);
    const json item = found["presets"][0];
    CHECK(item["available"] == true);
    CHECK(item["plugin_kind"] == "instrument");
    CHECK(item["info"]["articulation"] == "Spiccato");
    const json missing = s.call("preset_library", {{"query", "elsewhere"}})["presets"][0];
    CHECK(missing["available"] == false);
    CHECK(missing["reason"].get<std::string>().find("Some Sampler") != std::string::npos);
    CHECK(s.call("preset_library", {{"available_only", true}})["count"] == 1);
    CHECK(s.call("preset_library", {{"category", "strings"}})["count"] == 2);

    // One step: a new track with the plugin holding the preset's state; one undo takes it all away.
    const std::size_t before = s.bus.model().tracks.size();
    const json applied = s.call("preset_apply", {{"preset_id", item["preset_id"]}});
    REQUIRE(applied["ok"] == true);
    CHECK(applied["created_track"] == true);
    const auto instance = applied["instance_id"].get<std::uint32_t>();
    CHECK(s.param(instance, 0) == Approx(0.25F));
    CHECK(s.param(instance, 1) == Approx(0.75F));
    CHECK(s.bus.model().tracks.size() == before + 1);
    CHECK(s.call("command_undo", json::object())["undone"] == "Load Preset: Test Violins");
    CHECK(s.bus.model().tracks.size() == before);

    // A track already holding the plugin gets the preset loaded into its device.
    const json again = s.call("preset_apply", {{"plugin_id", kSynth}, {"name", "test violins"}});
    REQUIRE(again["ok"] == true);
    const auto track = again["track_id"].get<std::uint32_t>();
    const auto inst = again["instance_id"].get<std::uint32_t>();
    REQUIRE(s.call("plugin_set_param", {{"instance_id", inst}, {"param_id", 0}, {"normalized_value", 0.9}})["ok"] == true);
    const json into = s.call("preset_apply", {{"preset_id", item["preset_id"]}, {"track_id", track}});
    REQUIRE(into["ok"] == true);
    CHECK(into["created_track"] == false);
    CHECK(s.param(inst, 0) == Approx(0.25F));

    // Refusals say why and change nothing.
    const core::ProjectModel model = s.bus.model();
    const json refused = s.call("preset_apply", {{"preset_id", missing["preset_id"]}});
    CHECK(refused["ok"] == false);
    CHECK(refused["error"].get<std::string>().find("not installed") != std::string::npos);
    CHECK(s.call("preset_apply", {{"preset_id", "nope/nothing"}})["error"].get<std::string>().find("no preset") !=
          std::string::npos);
    CHECK(s.call("preset_apply", {{"preset_id", item["preset_id"]}, {"track_id", 0}})["ok"] == false);
    CHECK(s.bus.model() == model);

    // Saving from a slot with info, then changing and deleting it.
    const json saved = s.call("plugin_save_preset", {{"track_id", track}, {"slot_index", -1}, {"name", "Mine"},
                                                     {"info", {{"description", "bright"}, {"tags", {"lead"}}}}});
    REQUIRE(saved["ok"] == true);
    const std::string mine = saved["preset_id"];
    CHECK(s.call("plugin_save_preset", {{"track_id", track}, {"slot_index", -1}, {"name", "Bad"},
                                        {"info", {{"colour", 1}}}})["ok"] == false);
    const json info = s.call("preset_set_info", {{"preset_id", mine}, {"info", {{"category", "Lead"}}}});
    REQUIRE(info["ok"] == true);
    CHECK(info["info"]["description"] == "bright");
    CHECK(info["info"]["category"] == "Lead");
    CHECK(s.call("preset_set_info", {{"preset_id", mine}, {"info", {{"category", "Lead"}}}})["changed"] == false);
    CHECK(s.call("preset_set_info", {{"preset_id", mine}, {"info", {{"range_low", "C2"}}}})["ok"] == false);
    CHECK(s.call("plugin_load_preset", {{"track_id", track}, {"slot_index", -1}, {"preset_name", "Mine"}})["ok"] == true);
    CHECK(s.resource("baccan://presets/library")["total"] == 3);
    CHECK(s.call("preset_delete", {{"preset_id", mine}})["ok"] == true);
    CHECK(s.call("preset_delete", {{"preset_id", mine}})["ok"] == false);
}

TEST_CASE("Instrument catalogue: definitions, names from paths, load, capture, ready", "[mcp][catalogue]") {
    if (!synth_registered()) {
        SKIP("the test CLAP synth was not built");
    }
    Studio s("catalogue");
    const fs::path home = s.dir.path / "home";
    const fs::path defs = s.dir.path / "definitions";
    // A library kept in an ordinary folder, files named the way sample libraries often are.
    const fs::path orchestra = home / "Libraries" / "Orchestra";
    for (const char* f : {"Instruments/02 Single/01 Strings/Orchestra - 01 Violins - Spiccato.inst",
                          "Instruments/02 Single/01 Strings/Orchestra - 02 Violins - Legato.inst",
                          "Instruments/02 Single/02 Brass/Orchestra - 01 Horns.inst",
                          "Instruments/.previews/Orchestra - 01 Violins - Spiccato.inst",
                          "Samples/a.wav"}) {
        write(orchestra / f, "");
    }
    // A library named in a vendor's list inside a fake Wine prefix; only two fields are read.
    const fs::path prefix = home / ".wine-test";
    fs::create_directories(prefix / "drive_c" / "lists");
    fs::create_directories(prefix / "dosdevices");
    fs::create_directory_symlink("/", prefix / "dosdevices" / "z:");
    fs::create_directory_symlink("../drive_c", prefix / "dosdevices" / "c:");
    const fs::path choir = s.dir.path / "elsewhere" / "Choir Library";
    write(choir / "Instruments" / "Choir - Aahs.inst", "");
    std::string windows = "Z:" + choir.string();
    std::ranges::replace(windows, '/', '\\');
    write(prefix / "drive_c" / "lists" / "Choir.json",
          json{{"ContentDir", windows}, {"ContentVersion", "1.2"}, {"Serial", "SECRET-SERIAL-123"}}.dump());
    write(defs / "test.json", R"({
      "format": "baccan-instrument-definition", "format_version": 1,
      "id": "test-libraries", "name": "Test libraries",
      "plugin": {"names": ["Baccan Test CLAP Synth"]},
      "libraries": [
        {"kind": "folders", "paths": ["${HOME}/Libraries/*"]},
        {"kind": "json_field", "files": "${wine_prefix}/drive_c/lists/*.json",
         "path_field": "ContentDir", "version_field": "ContentVersion"}],
      "files": [{"kind": "instrument", "include": ["Instruments/**/*.inst"], "exclude": ["**/.previews/**"],
                 "base": "Instruments", "strip": ["^{library} - ", "^[0-9]+\\s+"],
                 "split": {"separator": " - ", "fields": ["instrument", "articulation"]},
                 "folders": {"strip": ["^[0-9]+\\s+"], "fields": ["category", "family"]}}],
      "load": {"method": "manual", "steps": ["Load {name} in {plugin}: {windows_file}"]}})");
    write(defs / "missing.json", R"({"format": "baccan-instrument-definition", "format_version": 1, "id": "other",
      "plugin": {"names": ["No Such Plugin"]}, "libraries": [{"kind": "folders", "paths": ["${HOME}/Libraries/*"]}],
      "files": [{"include": ["**/*.inst"]}]})");
    write(defs / "broken.json", R"({"format": "baccan-instrument-definition", "format_version": 1, "id": "x"})");
    s.instruments.configure({}, {defs}, [&] { return catalog::Environment{home, {prefix}, s.dir.path / "data"}; });

    const json list = s.call("instrument_catalog", {{"query", "violins orchestra"}, {"status", "needs_capture"}});
    REQUIRE(list["ok"] == true);
    REQUIRE(list["count"] == 2);
    REQUIRE(list["definition_errors"].size() == 1U);
    const json spiccato = list["entries"][0]["articulation"] == "Spiccato" ? list["entries"][0] : list["entries"][1];
    CHECK(spiccato["instrument"] == "Violins");
    CHECK(spiccato["category"] == "Single");
    CHECK(spiccato["family"] == "Strings");
    CHECK(spiccato["status"] == "needs_capture");
    CHECK(spiccato["plugin_name"] == "Baccan Test CLAP Synth");
    const json choir_entry = s.call("instrument_catalog", {{"query", "aahs"}, {"library", "Choir"}})["entries"][0];
    CHECK(choir_entry["library_version"] == "1.2");
    CHECK(choir_entry["windows_file"].get<std::string>().starts_with("Z:\\"));
    const json everything = s.call("instrument_catalog", {{"limit", 5000}});
    CHECK(everything.dump().find("SECRET-SERIAL") == std::string::npos);
    CHECK(everything["by_status"]["unavailable"] == 4); // the other definition: its plugin is missing
    CHECK(s.call("instrument_catalog", {{"status", "unavailable"}})["entries"][0]["reason"].get<std::string>().find(
              "No Such Plugin") != std::string::npos);
    CHECK(s.call("instrument_catalog", {{"status", "sometimes"}})["ok"] == false);

    // Load: the plugin goes on a new track and the person is told what to load.
    const std::string id = spiccato["entry_id"];
    const json load = s.call("instrument_load", {{"entry_id", id}});
    REQUIRE(load["ok"] == true);
    CHECK(load["loaded"] == false);
    CHECK(load["status"] == "needs_capture");
    CHECK(load["steps"][0].get<std::string>().find("Violins - Spiccato") != std::string::npos);
    CHECK(load["next"]["tool"] == "instrument_capture");
    const auto track = load["track_id"].get<std::uint32_t>();
    // The stand-in's state never changes size: nothing seems loaded, so a capture needs force.
    CHECK(s.call("instrument_capture", {{"entry_id", id}, {"track_id", track}})["ok"] == false);
    const json captured = s.call("instrument_capture", {{"entry_id", id}, {"track_id", track}, {"force", true},
                                                        {"info", {{"range_low", 55}, {"range_high", 100}}}});
    REQUIRE(captured["ok"] == true);
    CHECK(captured["info"]["library"] == "Orchestra");
    CHECK(captured["info"]["articulation"] == "Spiccato");
    CHECK(captured["info"]["range_low"] == 55);
    CHECK(captured["info"]["catalogue_entry"] == id);
    CHECK(s.call("instrument_capture", {{"entry_id", id}, {"track_id", 999}})["ok"] == false);

    // Ready: one step from now on.
    const json ready = s.call("instrument_catalog", {{"query", "violins spiccato"}, {"status", "ready"}})["entries"][0];
    CHECK(ready["status"] == "ready");
    CHECK(ready["preset_id"] == captured["preset_id"]);
    const json loaded = s.call("instrument_load", {{"entry_id", id}});
    REQUIRE(loaded["ok"] == true);
    CHECK(loaded["loaded"] == true);
    CHECK(loaded["created_track"] == true);
    CHECK(s.call("instrument_load", {{"entry_id", "nothing/here"}})["ok"] == false);
    const json unavailable = s.call("instrument_catalog", {{"status", "unavailable"}})["entries"][0];
    CHECK(s.call("instrument_load", {{"entry_id", unavailable["entry_id"]}})["error"].get<std::string>().find(
              "No Such Plugin") != std::string::npos);

    // Another project reuses the track ids: what instrument_load left behind is not compared with.
    const json choir_load = s.call("instrument_load", {{"entry_id", choir_entry["entry_id"]}});
    REQUIRE(choir_load["status"] == "needs_capture");
    const json again{{"entry_id", choir_entry["entry_id"]}, {"track_id", choir_load["track_id"]}};
    CHECK(s.call("instrument_capture", again)["ok"] == false);
    s.bus.reset_model(core::ProjectModel{s.bus.model()}); // as opening a project that holds the same track
    const json blind = s.call("instrument_capture", again);
    REQUIRE(blind["ok"] == true);
    CHECK(blind["warning"].is_string());

    // The resource summarises; without definitions the catalogue is simply empty.
    CHECK(s.resource("baccan://instruments/catalog")["definitions"].size() == 2U);
    s.instruments.configure({}, {}, {});
    const json none = s.call("instrument_catalog", json::object());
    CHECK(none["ok"] == true);
    CHECK(none["total"] == 0);
}

TEST_CASE("Instrument catalogue: Wine paths and plugin matching", "[catalogue]") {
    Folder dir("wine");
    const fs::path prefix = dir.path / "prefix";
    fs::create_directories(prefix / "drive_c" / "Program Files");
    fs::create_directories(prefix / "dosdevices");
    fs::create_directory_symlink("../drive_c", prefix / "dosdevices" / "c:");
    fs::create_directory_symlink("/", prefix / "dosdevices" / "z:");
    CHECK(catalog::windows_path(prefix / "drive_c" / "Program Files" / "a.nki", prefix) == "C:\\Program Files\\a.nki");
    CHECK(catalog::windows_path("/mnt/x/y.nki", prefix) == "Z:\\mnt\\x\\y.nki");
    CHECK(catalog::linux_path("Z:\\mnt\\x", prefix) == fs::path("/mnt/x"));
    CHECK(catalog::linux_path("Q:\\nothing", prefix).empty());
    CHECK(catalog::matches_words("Nucleus 16 Violins Spiccato", "the violins of Nucleus"));
    CHECK_FALSE(catalog::matches_words("Nucleus 16 Violins Spiccato", "violas of Nucleus"));
    CHECK(catalog::matches_words("Solo Violin Legato", "violins"));

    catalog::Definition d;
    d.plugin_names = {"Kontakt 8", "Kontakt 7"};
    d.plugin_vendor = "Native Instruments";
    plugins::PluginDescriptor k7;
    k7.id = "vst3.k7";
    k7.name = "Kontakt 7";
    k7.vendor = "Native Instruments";
    plugins::PluginDescriptor fake = k7;
    fake.id = "vst3.k8";
    fake.name = "Kontakt 8";
    fake.vendor = "Someone Else";
    std::string why;
    CHECK(catalog::resolve_plugin(d, {fake}, why) == std::nullopt);
    CHECK(why.find("not installed") != std::string::npos);
    const auto found = catalog::resolve_plugin(d, {fake, k7}, why);
    REQUIRE(found.has_value());
    CHECK(found->id == "vst3.k7");
    k7.status = plugins::ScanStatus::Crashed;
    CHECK(catalog::resolve_plugin(d, {k7}, why) == std::nullopt);
    CHECK(why.find("scan failed") != std::string::npos);
}

TEST_CASE("Presets: parameters set from Baccan follow the state, older files trust the state", "[mcp][presets]") {
    if (!synth_registered()) {
        SKIP("the test CLAP synth was not built");
    }
    Studio s("format");
    // The state says gain 0.25; the parameters saved beside it say 0.6 (a change the plugin had not
    // processed yet when the state was taken).
    core::UserPresetData p;
    p.name = "Two Says";
    p.plugin_id = kSynth;
    p.state_b64 = synth_state(0.25, 0.5);
    p.params = {{0U, 0.6F}};
    REQUIRE_FALSE(core::save_user_preset(p).empty());
    const std::string two = std::string(kSynth) + "/Two Says";
    const json fresh = s.call("preset_apply", {{"preset_id", two}});
    REQUIRE(fresh["ok"] == true);
    const auto inst = fresh["instance_id"].get<std::uint32_t>();
    CHECK(s.param(inst, 0) == Approx(0.6F)); // new device: the state, then the parameters
    const auto track = fresh["track_id"].get<std::uint32_t>();
    REQUIRE(s.call("plugin_set_param", {{"instance_id", inst}, {"param_id", 0}, {"normalized_value", 0.1}})["ok"] == true);
    REQUIRE(s.call("preset_apply", {{"preset_id", two}, {"track_id", track}})["ok"] == true);
    CHECK(s.param(inst, 0) == Approx(0.6F)); // the same device: likewise

    // Files of formats 1 and 2 list every parameter, whatever the state holds: writing them silenced
    // a Kontakt instrument whose values had not been read yet. Only the state counts.
    for (const int version : {1, 2}) {
        const std::string name = "Old " + std::to_string(version);
        write(core::user_presets_root() / kSynth / (name + ".json"),
              json{{"format", "baccan-preset"}, {"format_version", version}, {"name", name}, {"plugin_id", kSynth},
                   {"params", json::array({{{"id", 0}, {"value", 0.0}}})}, {"state_b64", synth_state(0.25, 0.5)}}
                  .dump());
        const std::string old = std::string(kSynth) + "/" + name;
        const json fresh_old = s.call("preset_apply", {{"preset_id", old}});
        REQUIRE(fresh_old["ok"] == true);
        CHECK(s.param(fresh_old["instance_id"].get<std::uint32_t>(), 0) == Approx(0.25F));
        // Into the plugin already there: the project's setting of the previous sound goes away too,
        // and one undo brings it back.
        REQUIRE(s.call("plugin_set_param", {{"instance_id", inst}, {"param_id", 0}, {"normalized_value", 0.9}})["ok"] ==
                true);
        REQUIRE(s.call("preset_apply", {{"preset_id", old}, {"track_id", track}})["ok"] == true);
        CHECK(s.param(inst, 0) == Approx(0.25F));
        CHECK(s.bus.device_params(track, -1).empty());
        REQUIRE(s.bus.undo());
        CHECK(s.bus.device_params(track, -1).size() == 1U);
    }
}

TEST_CASE("Presets: with a plugin state, only parameters set from Baccan are saved", "[mcp][presets]") {
    if (!synth_registered()) {
        SKIP("the test CLAP synth was not built");
    }
    Studio s("overrides");
    const json track = s.call("track_create", {{"name", "T"}, {"kind", "instrument"}});
    const json loaded = s.call("plugin_load", {{"track_id", track["track_id"]}, {"slot_role", "instrument"},
                                               {"plugin_id", kSynth}});
    REQUIRE(loaded["ok"] == true);
    const auto save = [&](const char* name) {
        const json r = s.call("plugin_save_preset", {{"track_id", track["track_id"]}, {"slot_index", -1},
                                                     {"name", name}});
        REQUIRE(r["ok"] == true);
        core::UserPresetData data;
        REQUIRE(core::load_user_preset(r["path"].get<std::string>(), data));
        CHECK_FALSE(data.state_b64.empty());
        return data.params;
    };
    CHECK(save("Untouched").empty()); // as after loading an instrument in the plugin's own window
    REQUIRE(s.call("plugin_set_param", {{"instance_id", loaded["instance_id"]}, {"param_id", 0},
                                        {"normalized_value", 0.3}})["ok"] == true);
    const auto set = save("One Set");
    REQUIRE(set.size() == 1U);
    CHECK(set.front().first == 0U);
    CHECK(set.front().second == Approx(0.3F));
}

#if defined(BACCAN_TEST_PLUGINS_DIR)
TEST_CASE("Presets: a VST3 plugin's MIDI controller parameters are marked and never saved", "[mcp][presets]") {
    auto& scanner = plugins::PluginScanner::global();
    std::string id;
    for (plugins::PluginDescriptor& d :
         plugins::scan_single_binary_in_process(fs::path(BACCAN_TEST_PLUGINS_DIR) / "test_vst3.vst3")) {
        if (d.name == "Baccan Native VST3 Synth") {
            id = d.id;
        }
        scanner.register_descriptor(std::move(d));
    }
    if (id.empty()) {
        SKIP("the test VST3 synth was not built");
    }
    Studio s("controllers");
    const json track = s.call("track_create", {{"name", "V"}, {"kind", "instrument"}});
    const json loaded = s.call("plugin_load", {{"track_id", track["track_id"]}, {"slot_role", "instrument"},
                                               {"plugin_id", id}});
    REQUIRE(loaded["ok"] == true);
    // The test plugin maps the mod wheel to "Harmonic Color" (tests/plugins/dummy_vst3_plugin.cpp).
    std::uint32_t color = 0;
    std::size_t marked = 0;
    const json params =
        s.resource("baccan://plugins/" + std::to_string(loaded["instance_id"].get<std::uint32_t>()) + "/parameters");
    for (const json& p : params.value("parameters", json::array())) {
        if (p.value("midi_controller", false)) {
            ++marked;
            color = p["id"].get<std::uint32_t>();
            CHECK(p["name"] == "Harmonic Color");
        }
    }
    REQUIRE(marked == 1U);
    // Both set from Baccan: the ordinary one is saved, the controller stand-in is not.
    const auto instance = loaded["instance_id"].get<std::uint32_t>();
    for (const std::uint32_t id : {color, color == 0U ? 1U : 0U}) {
        REQUIRE(s.call("plugin_set_param", {{"instance_id", instance}, {"param_id", id}, {"normalized_value", 0.4}})
                    ["ok"] == true);
    }
    const json saved = s.call("plugin_save_preset", {{"track_id", track["track_id"]}, {"slot_index", -1},
                                                     {"name", "No CC"}});
    REQUIRE(saved["ok"] == true);
    core::UserPresetData data;
    REQUIRE(core::load_user_preset(saved["path"].get<std::string>(), data));
    CHECK(std::ranges::none_of(data.params, [color](const auto& q) { return q.first == color; }));
    CHECK_FALSE(data.params.empty());
}
#endif
