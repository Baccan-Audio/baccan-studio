// The MCP coverage audit (docs/AUDIT_MCP.md): no refusal without a reason, no "ok" that did
// something else, schemas a strict client accepts.

#include "ai/mcp_server.hpp"
#include "audio/channel_strip.hpp"
#include "baccan_fx/fx_suite_dsp.hpp"
#include "audio/audio_engine.hpp"
#include "core/app_settings.hpp"
#include "core/audio_codecs.hpp"
#include "core/command_bus.hpp"
#include "core/command_catalog.hpp"
#include "core/job_registry.hpp"
#include "core/layout_store.hpp"
#include "core/project_session.hpp"
#include "core/video_encoder.hpp"
#include "core/wav_io.hpp"

#include "../player_test_utils.hpp"

#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <set>
#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

using nlohmann::json;
namespace core = baccan::core;

namespace {

struct Studio {
    baccan::audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    baccan::ai::McpServer mcp{bus, engine};
    std::uint32_t keys = 0;
    std::uint32_t audio = 0;
    std::uint32_t clip = 0;

    Studio() {
        bus.set_change_listener([this](const core::ProjectModel& p) { engine.sync_from_project(p); });
        keys = bus.create_track(core::TrackCategory::Instrument, "Keys");
        audio = bus.create_track(core::TrackCategory::Audio, "Take");
        clip = bus.create_midi_clip(keys, "Verse", 0.0, 8.0);
        bus.add_midi_note(keys, clip, 60, 100, 0.0, 1.0);
        engine.sync_from_project(bus.model());
    }

    json request(const std::string& method, const json& params) {
        const json req{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}};
        return json::parse(mcp.handle_jsonrpc_message(req.dump()));
    }
    json call(const std::string& tool, const json& args) {
        return request("tools/call", {{"name", tool}, {"arguments", args}});
    }
    /// The structured reply of a call that must succeed.
    json ok(const std::string& tool, const json& args) {
        const json r = call(tool, args);
        INFO(tool << " " << args.dump() << " -> " << r.dump());
        REQUIRE(r.contains("result"));
        CHECK_FALSE(r["result"].value("isError", false));
        return r["result"]["structuredContent"];
    }
    /// The reason of a call that must be refused and change nothing.
    std::string refused(const std::string& tool, const json& args) {
        const core::ProjectModel before = bus.model();
        const json r = call(tool, args);
        INFO(tool << " " << args.dump() << " -> " << r.dump());
        REQUIRE(r.contains("result"));
        CHECK(r["result"].value("isError", false));
        CHECK(bus.model() == before);
        const json payload = r["result"]["structuredContent"];
        const json error = payload.value("error", json(""));
        return error.is_string() ? error.get<std::string>() : error.dump();
    }
    json tools() { return request("tools/list", json::object())["result"]["tools"]; }
    json resource(const std::string& uri) {
        const json r = request("resources/read", {{"uri", uri}});
        INFO(uri << " -> " << r.dump());
        REQUIRE(r.contains("result"));
        return json::parse(r["result"]["contents"][0]["text"].get<std::string>());
    }
};

/// A stereo file: silent for `silent` frames, then a square wave of half full scale (100 frames a half).
std::string step_wav(const std::filesystem::path& file, std::size_t silent, std::size_t frames) {
    std::vector<float> samples(frames, 0.0F);
    for (std::size_t i = silent; i < frames; ++i) {
        samples[i] = ((i - silent) / 100) % 2 == 0 ? 0.5F : -0.5F;
    }
    REQUIRE(core::write_audio_file(file, samples.data(), samples.data(), frames, 48000,
                                   core::AudioExportFormat::WavFloat32, 0));
    return file.string();
}

bool says(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

/// Arguments that name nothing there is, built from a tool's own schema.
json nonsense(const json& tool) {
    json args = json::object();
    const json properties = tool.at("inputSchema").value("properties", json::object());
    for (const auto& [name, property] : properties.items()) {
        const json type = property.value("type", json("string"));
        const std::string kind = type.is_string() ? type.get<std::string>() : "number";
        if (name.find("path") != std::string::npos || name.find("dir") != std::string::npos || name == "folder") {
            args[name] = "/proc/baccan-nowhere/x"; // nothing can be written there
        } else if (kind == "integer") {
            args[name] = 999999;
        } else if (kind == "number") {
            args[name] = 999999.0;
        } else if (kind == "boolean") {
            args[name] = true;
        } else if (kind == "array") {
            args[name] = json::array({999999});
        } else if (kind == "object") {
            args[name] = json::object();
        } else {
            args[name] = "__nothing__";
        }
    }
    return args;
}

} // namespace

TEST_CASE("MCP: no tool fails without saying why", "[mcp][audit]") {
    Studio s;
    std::vector<std::string> silent;
    for (const json& tool : s.tools()) {
        const std::string name = tool.at("name");
        for (const json& args : {nonsense(tool), json::object()}) {
            const json r = s.call(name, args);
            if (r.contains("error")) {
                if (r["error"].value("message", std::string{}).empty()) {
                    silent.push_back(name);
                }
                continue;
            }
            if (r["result"].value("isError", false)) {
                const json payload = r["result"].value("structuredContent", json::object());
                if (!payload.contains("error") || payload["error"] == "") {
                    silent.push_back(name + " " + args.dump());
                }
            }
        }
    }
    INFO(json(silent).dump(1));
    CHECK(silent.empty());
}

TEST_CASE("MCP: refusals name what is missing", "[mcp][audit]") {
    Studio s;
    CHECK(says(s.refused("track_rename", {{"track_id", 77}, {"name", "x"}}), "there is no track 77"));
    CHECK(says(s.refused("clip_delete", {{"track_id", s.keys}, {"clip_id", 55}}), "\"Verse\""));
    CHECK(says(s.refused("marker_delete", {{"marker_id", 9}}), "there is no marker 9"));
    CHECK(says(s.refused("command_redo", json::object()), "nothing to redo"));
    CHECK(says(s.refused("signature_set", {{"bar", 1}, {"numerator", 5}, {"denominator", 3}}), "denominator"));
    CHECK(says(s.refused("player_sound_install", {{"library_id", "rubner-double-bass"}}), "consent"));
    CHECK(says(s.refused("player_sound_cancel", json::object()), "No sound library"));
}

TEST_CASE("MCP: schemas are objects a strict client accepts", "[mcp][audit]") {
    Studio s;
    for (const json& tool : s.tools()) {
        INFO(tool.at("name"));
        CHECK(tool.at("inputSchema").at("type") == "object");
        CHECK(tool.at("inputSchema").at("properties").is_object());
        CHECK_FALSE(tool.value("description", std::string{}).empty());
    }
}

TEST_CASE("MCP: every argument is described", "[mcp][audit]") {
    Studio s;
    std::vector<std::string> silent;
    for (const json& tool : s.tools()) {
        for (const auto& [name, property] : tool.at("inputSchema").at("properties").items()) {
            if (property.value("description", std::string{}).empty()) {
                silent.push_back(tool.at("name").get<std::string>() + "." + name);
            }
        }
    }
    INFO(json(silent).dump(1));
    CHECK(silent.empty());
    const json templates = s.request("resources/templates/list", json::object())["result"]["resourceTemplates"];
    CHECK(std::ranges::any_of(templates, [](const json& t) { return t["uriTemplate"] == "baccan://tracks/{track_id}"; }));
    s.ok("transport_set_state", {{"metronome", true}});
    const json undone = s.ok("command_undo", json::object());
    CHECK(undone.at("undone").is_string());
}

TEST_CASE("MCP: an instrument never lands in an effect slot, nor an effect on the instrument", "[mcp][audit]") {
    Studio s;
    const std::string why = s.refused(
        "plugin_load", {{"track_id", s.audio}, {"slot_role", "insert_fx"}, {"slot_index", 2},
                        {"plugin_id", "baccan.synth"}});
    CHECK(says(why, "is not an effect"));
    s.refused("plugin_load", {{"track_id", s.keys}, {"slot_role", "instrument"}, {"plugin_id", "baccan.reverb"}});
    s.refused("plugin_load", {{"track_id", s.keys}, {"slot_role", "instrument"}, {"plugin_id", "builtin.delay"}});
    s.ok("plugin_load", {{"track_id", s.keys}, {"slot_role", "instrument"}, {"plugin_id", "builtin.basic_synth"}});
    s.ok("plugin_load", {{"track_id", s.keys}, {"slot_role", "insert_fx"}, {"plugin_id", "builtin.delay"}});

    const json catalog = json::parse(s.request("resources/read", {{"uri", "baccan://plugins/catalog"}})
                                         ["result"]["contents"][0]["text"].get<std::string>());
    for (const char* id : {"builtin.basic_synth", "builtin.delay", "builtin.reverb"}) {
        CHECK(std::ranges::any_of(catalog["plugins"], [&](const json& p) { return p["plugin_id"] == id; }));
    }
}

TEST_CASE("MCP: edits that would lose or invent something are refused or reported", "[mcp][audit]") {
    Studio s;
    CHECK(says(s.refused("clip_trim_start", {{"track_id", s.keys}, {"clip_id", s.clip}, {"new_start_beat", 50}}),
               "nothing would be left"));
    const json loop = s.ok("transport_set_loop", {{"enabled", true}, {"start_beat", 8}, {"end_beat", 4}});
    CHECK(loop.at("clamped") == json::array({"end_beat"}));
    const json state = s.ok("transport_set_state", {{"bpm", 5000}});
    CHECK(state.at("bpm") == 999.0);
    CHECK(state.at("clamped") == json::array({"bpm"}));

    s.mcp.set_settings_handlers([] { return json{{"ui_scale", 1.0}, {"audio", {{"buffer", 256}}}}.dump(); },
                                [](const std::string&, std::string&) { return true; });
    CHECK(says(s.refused("settings_set", {{"path", "nope.nope"}, {"value", 1}}), "unknown setting"));
    CHECK(says(s.refused("settings_set", {{"path", "audio.nope"}, {"value", 1}}), "buffer"));
    s.ok("settings_set", {{"path", "audio.buffer"}, {"value", 128}});
}

TEST_CASE("MCP: notes of an existing clip are added, changed and deleted", "[mcp][audit]") {
    Studio s;
    const json added = s.ok("midi_add_notes", {{"track_id", s.keys}, {"clip_id", s.clip},
                                               {"notes", {{{"pitch", 64}, {"start_beat", 1}, {"length_beats", 1}},
                                                          {{"pitch", 67}, {"start_beat", 2}, {"length_beats", 1},
                                                           {"velocity", 90}}}}});
    REQUIRE(added.at("note_ids").size() == 2);
    const json first = added.at("note_ids").at(0);
    const auto undo = s.bus.undo_count();
    const json moved = s.ok("midi_update_notes", {{"track_id", s.keys}, {"clip_id", s.clip},
                                                  {"note_ids", {first}}, {"transpose", 12}, {"move_beats", 0.5}});
    CHECK(moved.at("notes").at(0).at("pitch") == 76);
    CHECK(moved.at("notes").at(0).at("start_beat") == 1.5);
    CHECK(moved.at("notes").at(0).at("note_id") == first);
    CHECK(s.bus.undo_count() == undo + 1);
    s.ok("midi_update_notes", {{"track_id", s.keys}, {"clip_id", s.clip},
                               {"notes", {{{"note_id", first}, {"velocity", 10}, {"length_beats", 2}}}}});
    CHECK(says(s.refused("midi_update_notes", {{"track_id", s.keys}, {"clip_id", s.clip}, {"transpose", 100}}),
               "outside 0..127"));
    CHECK(says(s.refused("midi_add_notes", {{"track_id", s.keys}, {"clip_id", s.clip},
                                            {"notes", {{{"pitch", 60}, {"start_beat", 0}}}}}),
               "length_beats"));
    s.ok("midi_delete_notes", {{"track_id", s.keys}, {"clip_id", s.clip}, {"note_ids", {first}}});
    CHECK(s.bus.model().find_clip(s.keys, s.clip)->notes.size() == 2);
    s.ok("midi_delete_notes", {{"track_id", s.keys}, {"clip_id", s.clip}, {"all", true}});
    CHECK(s.bus.model().find_clip(s.keys, s.clip)->notes.empty());
    REQUIRE(s.bus.undo());
    CHECK(s.bus.model().find_clip(s.keys, s.clip)->notes.size() == 2);
}

TEST_CASE("MCP: clips move in time and between tracks, grow and go away", "[mcp][audit]") {
    Studio s;
    const std::uint32_t other = s.bus.create_track(core::TrackCategory::Instrument, "Second");
    const auto undo = s.bus.undo_count();
    const json moved = s.ok("clip_move", {{"track_id", s.keys}, {"clip_id", s.clip}, {"delta_beats", 4},
                                          {"target_track_id", other}});
    CHECK(moved.at("clips").at(0).at("start_beat") == 4.0);
    CHECK(s.bus.undo_count() == undo + 1);
    REQUIRE(s.bus.model().find_clip(other, s.clip) != nullptr);
    CHECK(s.bus.model().find_clip(s.keys, s.clip) == nullptr);
    CHECK(s.bus.model().find_clip(other, s.clip)->notes.size() == 1);
    CHECK(says(s.refused("clip_move", {{"track_id", other}, {"clip_id", s.clip}, {"target_track_id", s.audio}}),
               "audio clips on audio tracks"));
    s.refused("clip_move", {{"track_id", other}, {"clip_id", s.clip}, {"delta_beats", -40}});
    s.ok("clip_set_length", {{"track_id", other}, {"clip_id", s.clip}, {"length_beats", 32}});
    CHECK(s.bus.model().find_clip(other, s.clip)->length_beats == 32.0);
    s.ok("clips_delete", {{"clips", {{{"track_id", other}, {"clip_id", s.clip}}}}});
    CHECK(s.bus.model().find_clip(other, s.clip) == nullptr);
}

TEST_CASE("MCP: a project is opened or started, never dropping unsaved work unasked", "[mcp][audit]") {
    const baccan::test::TempDir dir{"mcp-project"};
    Studio s; // it has unsaved tracks
    CHECK(says(s.refused("project_new", json::object()), "unsaved changes"));
    const std::string file = (dir.path / "song.baccan").string();
    s.ok("project_save", {{"path", file}});
    s.ok("project_new", json::object());
    CHECK(s.bus.model().find_track(s.keys) == nullptr);
    const json opened = s.ok("project_open", {{"path", file}});
    CHECK(std::ranges::any_of(opened.at("tracks"), [](const json& t) { return t.at("name") == "Keys"; }));
    s.bus.create_track(core::TrackCategory::Instrument, "New");
    CHECK(says(s.refused("project_open", {{"path", file}}), "unsaved changes"));
    s.ok("project_open", {{"path", file}, {"discard_changes", true}});
    CHECK(says(s.refused("project_open", {{"path", (dir.path / "none.baccan").string()}}), ""));
}

TEST_CASE("MCP: switches list their choices and parameters take the text they show", "[mcp][audit]") {
    Studio s;
    s.ok("plugin_load", {{"track_id", s.keys}, {"slot_role", "instrument"}, {"plugin_id", "baccan.sampler"}});
    const std::uint32_t instance = s.bus.model().find_track(s.keys)->instrument->instance_id;
    const auto parameters = [&] {
        const json r = s.request("resources/read", {{"uri", "baccan://plugins/" + std::to_string(instance) +
                                                                "/parameters"}});
        return json::parse(r["result"]["contents"][0]["text"].get<std::string>())["parameters"];
    };
    const json before = parameters();
    const auto filter = std::ranges::find_if(before, [](const json& p) { return p.contains("choices"); });
    REQUIRE(filter != before.end());
    const json& choices = (*filter)["choices"];
    REQUIRE(choices.size() >= 2);
    // Every listed label selects the choice that shows it.
    for (const json& choice : choices) {
        const json set = s.ok("plugin_set_param", {{"instance_id", instance}, {"param_id", (*filter)["id"]},
                                                   {"value_text", choice["label"]}});
        CHECK(set["display"] == choice["label"]);
        const json by_value = s.ok("plugin_set_param", {{"instance_id", instance}, {"param_id", (*filter)["id"]},
                                                        {"normalized_value", choice["normalized_value"]}});
        CHECK(by_value["display"] == choice["label"]);
    }
    CHECK(says(s.refused("plugin_set_param", {{"instance_id", instance}, {"param_id", (*filter)["id"]},
                                              {"value_text", "banana"}}),
               "Choices:"));
    const json gain = s.ok("plugin_set_param", {{"instance_id", instance}, {"param_name", "gain"},
                                                {"value_text", "-6 dB"}});
    CHECK(says(gain["display"].get<std::string>(), "-6.0"));
    CHECK(says(s.refused("plugin_set_params_batch",
                         {{"instance_id", instance}, {"params", {{"gain", "-3 dB"}, {"no_such", 0.5}}}}),
               "no_such"));
    // A run of changes to one parameter is one undo step.
    s.bus.break_coalescing();
    const auto undo = s.bus.undo_count();
    for (const double v : {0.2, 0.3, 0.4}) {
        s.ok("plugin_set_param", {{"instance_id", instance}, {"param_name", "pan"}, {"normalized_value", v}});
    }
    CHECK(s.bus.undo_count() == undo + 1);
}

TEST_CASE("MCP: export_video writes the song with the visualizer's picture as an MP4", "[mcp][audit][visualizer]") {
    if (!baccan::core::video_export_available()) {
        SKIP("this FFmpeg cannot write videos");
    }
    const baccan::test::TempDir dir{"mcp-video"};
    Studio s;
    s.ok("clip_set_length", {{"track_id", s.keys}, {"clip_id", s.clip}, {"length_beats", 2}});
    const std::string file = (dir.path / "song.mp4").string();
    // Without a visualizer: the default look on the Master.
    const json plain = s.ok("export_video", {{"path", file}, {"width", 320}, {"height", 180}, {"fps", 15},
                                             {"tail_beats", 0}});
    CHECK(std::filesystem::file_size(file) > 1000);
    CHECK(plain.at("picture_follows_track_id") == 0);
    CHECK(says(plain.at("look").get<std::string>(), "default"));
    CHECK(plain.at("frames").get<int>() >= 10);
    // With one on the keys track: its look, its signal.
    const json loaded = s.ok("plugin_load", {{"track_id", s.keys}, {"slot_role", "insert_fx"}, {"slot_index", 0},
                                             {"plugin_id", "baccan.visualizer"}});
    s.ok("plugin_load_preset", {{"track_id", s.keys}, {"slot_index", 0}, {"preset_name", "Ocean Ring"}});
    const json styled = s.ok("export_video", {{"path", file}, {"width", 320}, {"height", 180}, {"fps", 15},
                                              {"start_beat", 0}, {"end_beat", 1}});
    CHECK(styled.at("picture_follows_track_id") == s.keys);
    CHECK(says(styled.at("look").get<std::string>(), "Visualizer"));
    // Every refusal says why.
    CHECK(says(s.refused("export_video", json::object()), "path"));
    CHECK(says(s.refused("export_video", {{"path", "song.mp4"}}), "absolute"));
    CHECK(says(s.refused("export_video", {{"path", (dir.path / "a.mov").string()}}), ".mp4"));
    CHECK(says(s.refused("export_video", {{"path", file}, {"width", 321}}), "even"));
    CHECK(says(s.refused("export_video", {{"path", file}, {"fps", 500}}), "fps"));
    CHECK(says(s.refused("export_video", {{"path", file}, {"range", "loop"}}), "loop"));
    CHECK(says(s.refused("export_video", {{"path", (dir.path / "no" / "x.mp4").string()}}), "does not exist"));
    CHECK(says(s.refused("export_video", {{"path", file}, {"instance_id", 99999}}), "not a Baccan Visualizer"));
    (void)loaded;
}

TEST_CASE("MCP: a mix is measured, written to a file and its waveform read", "[mcp][audit]") {
    const baccan::test::TempDir dir{"mcp-listen"};
    Studio s;
    s.ok("clip_set_length", {{"track_id", s.keys}, {"clip_id", s.clip}, {"length_beats", 4}});
    const json mix = s.ok("audio_analyze", json::object());
    CHECK_FALSE(mix.at("silent").get<bool>());
    CHECK(mix.at("peak_dbfs").get<double>() > -60.0);
    CHECK(mix.at("spectrum").size() == 30);
    const json quiet = s.ok("audio_analyze", {{"track_id", s.audio}});
    CHECK(quiet.at("silent").get<bool>());

    const std::string file = (dir.path / "mix.wav").string();
    const json written = s.ok("export_mix", {{"path", file}, {"format", "float32"}});
    CHECK(std::filesystem::file_size(file) > 1000);
    CHECK_FALSE(written.at("silent").get<bool>());
    CHECK(says(s.refused("export_mix", {{"path", (dir.path / "no" / "x.wav").string()}}), "does not exist"));
    CHECK(says(s.refused("export_mix", {{"path", file}, {"range", "loop"}}), "loop"));

    const json added = s.ok("clip_create_audio", {{"track_id", s.audio}, {"audio_path", file}, {"start_beat", 0}});
    const json wave = s.ok("audio_waveform", {{"track_id", s.audio}, {"clip_id", added.at("clip_id")},
                                              {"bins", 16}, {"zero_crossing_near", 1000}});
    CHECK(wave.at("peaks").size() == 16);
    CHECK(wave.at("zero_crossing").is_number());
}


TEST_CASE("MCP: a clip's waveform counts samples as the Audio Editor does", "[mcp][audit]") {
    const baccan::test::TempDir dir{"mcp-wave"};
    Studio s; // 120 BPM: a beat is 24000 samples
    const std::string file = step_wav(dir.path / "step.wav", 24000, 96000);
    const json made = s.ok("clip_create_audio", {{"track_id", s.audio}, {"audio_path", file}, {"start_beat", 0}});
    const json at{{"track_id", s.audio}, {"clip_id", made.at("clip_id")}};
    const auto wave = [&](int from, int to) {
        json args = at;
        args.update({{"start", from}, {"end", to}, {"bins", 1}});
        return s.ok("audio_waveform", args);
    };
    CHECK(wave(0, 1000).at("peaks").at(0).at(1) == 0.0);
    s.ok("clip_trim_start", {{"track_id", s.audio}, {"clip_id", made.at("clip_id")}, {"new_start_beat", 1}});
    const json trimmed = wave(0, 1000);
    CHECK(trimmed.at("peaks").at(0).at(0) == -0.5);
    CHECK(trimmed.at("peaks").at(0).at(1) == 0.5);
    CHECK(trimmed.at("length_frames") == s.ok("audio_clip_info", at).at("length_frames"));
    json past = at;
    past["end"] = 96000; // the clip plays 72000 samples now
    s.refused("audio_waveform", past);

    json edit = at;
    edit.update({{"operation", "silence"}, {"start", 130}, {"end", 5030}, {"snap_to_zero", true}, {"wait_ms", 50}});
    const json snapped = s.ok("audio_clip_edit", edit).at("snapped");
    REQUIRE(snapped.size() == 2);
    CHECK(snapped.at(0).at("applied").get<int>() % 100 == 0);
}

TEST_CASE("MCP: a typed value keeps its unit and a clamp is told", "[mcp][audit]") {
    Studio s;
    s.ok("plugin_load", {{"track_id", s.keys}, {"slot_role", "instrument"}, {"plugin_id", "baccan.synth"}});
    const std::uint32_t instance = s.bus.model().find_track(s.keys)->instrument->instance_id;
    const json cutoff{{"instance_id", instance}, {"param_name", "cutoff"}};
    const auto with = [&](const char* text) {
        json args = cutoff;
        args["value_text"] = text;
        return args;
    };
    CHECK(says(s.refused("plugin_set_param", with("-6 dB")), "unit"));
    CHECK_FALSE(s.ok("plugin_set_param", with("1 kHz")).contains("clamped"));
    const json high = s.ok("plugin_set_param", with("90 kHz"));
    CHECK(high.at("clamped").at(0).at("requested") == "90 kHz");
    const json batch = s.ok("plugin_set_params_batch", {{"instance_id", instance}, {"params", {{"cutoff", "1 Hz"}}}});
    CHECK(batch.at("clamped").size() == 1);

    // Saving ends an undo step: undo comes back to what was saved.
    const baccan::test::TempDir dir{"mcp-undo-save"};
    const auto set = [&](double v) {
        json args = cutoff;
        args["normalized_value"] = v;
        return s.ok("plugin_set_param", args).at("normalized_value").get<double>();
    };
    const double saved = set(0.25);
    s.ok("project_save", {{"path", (dir.path / "u.baccan").string()}});
    json summary = s.resource("baccan://project/summary");
    CHECK(summary.at("unsaved_changes") == false);
    CHECK(says(summary.at("file").get<std::string>(), "u.baccan"));
    set(0.75);
    CHECK(s.resource("baccan://project/summary").at("unsaved_changes") == true);
    s.ok("command_undo", json::object());
    const core::DeviceInstanceModel& device = *s.bus.model().find_track(s.keys)->instrument;
    const auto id = s.resource("baccan://plugins/" + std::to_string(instance) + "/parameters")["parameters"];
    const auto found = std::ranges::find_if(id, [](const json& p) { return p.at("name") == "Cutoff"; });
    REQUIRE(found != id.end());
    CHECK(std::fabs(found->at("normalized_value").get<double>() - saved) < 1e-5);
    CHECK(device.instance_id == instance);
}

TEST_CASE("MCP: what cannot be done is refused with its reason", "[mcp][audit]") {
    Studio s;
    const json notes{{"track_id", s.keys}, {"clip_id", s.clip}};
    const auto on = [&](json extra) {
        json args = notes;
        args.update(extra);
        return args;
    };
    const std::uint32_t note = s.bus.model().find_clip(s.keys, s.clip)->notes.front().note_id;
    CHECK(says(s.refused("midi_update_notes", on({{"notes", {{{"note_id", note}, {"velocity", 5}}}}, {"transpose", 2}})),
               "cannot go with notes"));
    CHECK(says(s.refused("midi_quantize", on({{"grid_beats", 0.25}, {"note_ids", {99999}}})), "no note 99999"));
    CHECK(says(s.refused("midi_quantize", on({{"grid_beats", 0.25}, {"strength", 5}})), "0 to 1"));
    CHECK(s.ok("midi_quantize", on({{"grid_beats", 0.25}})).at("changed") == false);
    s.ok("marker_add", {{"beat", 4}, {"name", "A"}});
    const std::uint32_t marker = s.bus.model().markers.front().marker_id;
    CHECK(says(s.refused("marker_update", {{"marker_id", marker}}), "beat, name or color"));
    s.ok("marker_update", {{"marker_id", marker}, {"name", "A"}}); // already so
    CHECK(says(s.refused("midi_learn_remove", {{"mapping_id", 999}}), "no MIDI mappings"));
    CHECK(says(s.refused("tempo_move_point", {{"from_beat", 12}, {"to_beat", 16}}), "no tempo point"));
    CHECK(says(s.refused("clip_trim_start", on({{"new_start_beat", -5}})), "0 or more"));
    CHECK(says(s.refused("clip_duplicate", {{"clips", {{{"track_id", s.keys}, {"clip_id", 4444}}}}}), "no clip 4444"));
    CHECK(says(s.refused("clip_paste", {{"clips", {{{"track_id", s.keys}, {"clip_id", s.clip}}}},
                                        {"at_beat", 16}, {"target_track_id", s.audio}}),
               "audio tracks"));
    CHECK(says(s.refused("export_mix", {{"path", "mix.wav"}}), "absolute"));
    CHECK(says(s.refused("export_mix", {{"path", "/tmp/x.wav"}, {"sample_rate", 12345}}), "sample_rate"));
    const json named = s.ok("midi_add_notes", on({{"notes", {{{"pitch", "C5"}, {"start_beat", 3}, {"length_beats", 1}}}}}));
    CHECK(s.bus.model().find_clip(s.keys, s.clip)->notes.back().pitch == 72);
    CHECK(named.at("note_ids").size() == 1);

    s.ok("plugin_load", {{"track_id", s.keys}, {"slot_role", "instrument"}, {"plugin_id", "baccan.synth"}});
    s.ok("track_freeze", {{"track_id", s.keys}});
    const json clips{{"clips", {{{"track_id", s.keys}, {"clip_id", s.clip}}}}};
    json muted = clips;
    muted["muted"] = true;
    CHECK(says(s.refused("clip_set_muted", muted), "frozen"));
    CHECK(says(s.refused("clip_duplicate", clips), "frozen"));
    CHECK(says(s.refused("clips_delete", clips), "frozen"));
    CHECK(says(s.refused("clips_delete", {{"track_id", s.keys}, {"clip_id", s.clip}}), "frozen"));
    CHECK(says(s.refused("midi_quantize", on({{"grid_beats", 1}})), "frozen"));
    CHECK(says(s.refused("automation_set_lane", {{"track_id", s.keys}, {"target", "device_param"},
                                                 {"slot_index", -1}, {"param_name", "cutoff"},
                                                 {"points", {{{"beat", 0}, {"value", 0.5}}}}}),
               "frozen"));
    // The project itself refuses too: nothing is reported as made.
    CHECK(s.bus.duplicate_clips({{s.keys, s.clip, 0.0}}, 0.0).empty());
}

TEST_CASE("MCP: one controller point is added, moved and deleted", "[mcp][audit]") {
    Studio s;
    const json base{{"track_id", s.keys}, {"clip_id", s.clip}, {"kind", "cc"}, {"number", 11}};
    const auto with = [&](json extra) {
        json args = base;
        args.update(extra);
        return args;
    };
    const json made = s.ok("midi_edit_controller_point", with({{"action", "add"}, {"beat", 1}, {"value", 0.5}}));
    const json id = made.at("point_id");
    s.ok("midi_edit_controller_point", with({{"action", "move"}, {"point_id", id}, {"value", 0.75}}));
    CHECK(s.bus.model().find_clip(s.keys, s.clip)->controllers.front().points.front().value == 0.75F);
    CHECK(says(s.refused("midi_edit_controller_point", with({{"action", "delete"}, {"point_id", 999}})), "point_id"));
    s.ok("midi_edit_controller_point", with({{"action", "delete"}, {"point_id", id}}));
}

TEST_CASE("MCP: the sampler reports unread files, snaps points and moves only slices", "[mcp][audit]") {
    const baccan::test::TempDir dir{"mcp-slices"};
    Studio s;
    const std::string file = step_wav(dir.path / "hits.wav", 0, 48000);
    const json loaded = s.ok("sampler_add_samples",
                             {{"audio_paths", {file, (dir.path / "gone.wav").string()}}});
    CHECK(loaded.at("unread_files").size() == 1);
    const json track = loaded.at("track_id");
    const json zone = loaded.at("zone_ids").at(0);
    CHECK(says(s.refused("sampler_move_slice", {{"track_id", track}, {"zone_id", zone}, {"frame", 10}}), "not sliced"));
    const json set = s.ok("sampler_set_zone", {{"track_id", track}, {"zone_id", zone}, {"start", 140},
                                               {"snap_to_zero", true}, {"detect_root", false}});
    CHECK(set.at("snapped").at(0).at("applied").get<int>() % 100 == 0);

    const json sliced = s.ok("sampler_slice", {{"track_id", track}, {"method", "equal"}, {"count", 4},
                                               {"write_midi", false}});
    const json zones = sliced.at("zone_ids");
    REQUIRE(zones.size() == 4);
    const json moved = s.ok("sampler_move_slice", {{"track_id", track}, {"zone_id", zones.at(1)}, {"frame", 0}});
    CHECK(moved.at("clamped").at(0).at("requested") == 0);
    CHECK(moved.at("start").get<int>() > 0);
}

TEST_CASE("MCP: settings keep their kind and range", "[mcp][audit]") {
    Studio s;
    core::AppSettings settings;
    s.mcp.set_settings_handlers([&] { return core::to_json(settings); },
                                [&](const std::string& patch, std::string& error) {
                                    const auto next = core::apply_settings_patch(settings, patch, &error);
                                    if (next.has_value()) {
                                        settings = *next;
                                    }
                                    return next.has_value();
                                });
    const auto set = [](const char* path, json value) { return json{{"path", path}, {"value", std::move(value)}}; };
    CHECK(says(s.refused("settings_set", set("ui_scale", "big")), "a number"));
    CHECK(says(s.refused("settings_set", set("mcp.enabled", "no")), "true or false"));
    CHECK(says(s.refused("settings_set", set("autosave_interval_s", -5)), "whole number"));
    CHECK(says(s.refused("settings_set", set("renderer", "metal")), "does not take"));
    CHECK(says(s.refused("settings_set", set("theme", "neon")), "does not take"));
    CHECK(says(s.refused("settings_set", set("theme", 2)), "text"));
    CHECK(says(s.refused("settings_set", set("pitch_preview", "loud")), "does not take"));
    CHECK(says(s.refused("settings_set", set("mcp.http_port", 80)), "1024"));
    const json clamped = s.ok("settings_set", set("autosave_interval_s", 5));
    CHECK(clamped.at("clamped").at(0).at("applied") == 15);
    CHECK_FALSE(s.ok("settings_set", set("ui_scale", 1.25)).contains("clamped"));
    CHECK(settings.ui_scale == 1.25F);
    s.ok("settings_set", set("theme", "daylight")); // the interface theme (docs/UI_DESIGN.md)
    CHECK(settings.theme == "daylight");
}

TEST_CASE("MCP: the editor frame's bypass, A/B, randomise, presets and favourites", "[mcp][audit][frame]") {
    Studio s;
    core::AppSettings settings;
    s.mcp.set_settings_handlers([&] { return core::to_json(settings); },
                                [&](const std::string& patch, std::string& error) {
                                    const auto next = core::apply_settings_patch(settings, patch, &error);
                                    if (next.has_value()) {
                                        settings = *next;
                                    }
                                    return next.has_value();
                                });
    s.ok("plugin_load", {{"track_id", s.keys}, {"slot_role", "insert_fx"}, {"slot_index", 0},
                         {"plugin_id", "baccan.compressor"}});
    const json slot{{"track_id", s.keys}, {"slot_index", 0}};
    const auto with = [&slot](json more) {
        json all = slot;
        for (auto& [k, v] : more.items()) {
            all[k] = v;
        }
        return all;
    };
    const auto model = [&]() -> const core::DeviceInstanceModel& { return *s.bus.model().find_track(s.keys)->inserts[0]; };

    // Bypass: an effect, one undo step, saved in the project; an instrument is refused with a reason.
    CHECK(s.ok("plugin_set_bypass", with({{"bypassed", true}})).at("changed") == true);
    CHECK(model().bypassed);
    CHECK(s.engine.graph().find_strip(s.keys)->is_insert_bypassed(0));
    CHECK(s.ok("analyzer_read", {{"instance_id", model().instance_id}}).at("bypassed") == true);
    CHECK(s.ok("plugin_set_bypass", with({{"bypassed", true}})).at("changed") == false);
    CHECK(s.resource("baccan://tracks/" + std::to_string(s.keys)).at("plugins").at(1).at("bypassed") == true);
    s.ok("command_undo", json::object());
    CHECK_FALSE(model().bypassed);
    CHECK(says(s.refused("plugin_set_bypass", {{"track_id", s.keys}, {"slot_index", -1}, {"bypassed", true}}),
               "mute"));
    CHECK(says(s.refused("plugin_set_bypass", slot), "bypassed is required"));

    // A/B: the first switch copies A; a change on B, then back to A and to B again; undo keeps both sides.
    const std::uint32_t threshold = baccan::fx::BaccanCompressor::ThresholdDb;
    s.ok("plugin_set_param", with({{"param_id", threshold}, {"normalized_value", 0.2}}));
    CHECK(s.ok("plugin_compare", with({{"action", "switch"}})).at("current") == "B");
    s.ok("plugin_set_param", with({{"param_id", threshold}, {"normalized_value", 0.9}}));
    CHECK(s.ok("plugin_compare", with({{"action", "switch"}})).at("current") == "A");
    const auto value = [&]() {
        for (const auto& [id, v] : model().params) {
            if (id == threshold) {
                return v;
            }
        }
        return -1.0F;
    };
    CHECK(value() == 0.2F);
    CHECK(s.ok("plugin_compare", with({{"action", "switch"}})).at("current") == "B");
    CHECK(value() == 0.9F);
    s.ok("command_undo", json::object());
    CHECK(model().compare_slot == 'A');
    CHECK(value() == 0.2F);
    CHECK(s.ok("plugin_compare", with({{"action", "status"}})).at("other_stored") == true);
    CHECK(says(s.refused("plugin_compare", with({{"action", "swap"}})), "switch"));
    s.ok("plugin_compare", with({{"action", "copy"}}));
    CHECK(says(s.refused("plugin_compare", with({{"action", "copy"}})), "already"));

    // Randomise: repeatable with a seed, one undo step, the soft-limiter switch left alone.
    const auto limiter_before = model().params;
    const json r1 = s.ok("plugin_randomize", with({{"amount", 0.5}, {"seed", 42}}));
    CHECK(r1.at("seed") == 42);
    CHECK(r1.at("parameters_changed").get<int>() == 5); // not the switch, not the makeup
    const auto after_first = model().params;
    s.ok("command_undo", json::object());
    CHECK(model().params == limiter_before);
    s.ok("plugin_randomize", with({{"amount", 0.5}, {"seed", 42}}));
    CHECK(model().params == after_first);
    CHECK(says(s.refused("plugin_randomize", with({{"amount", 3}})), "0.05 to 1"));
    CHECK(says(s.refused("plugin_randomize", with({{"seed", -1}})), "whole number"));

    // Presets: next and previous step through the list; the one in use is reported; favourites are a setting.
    const json first = s.ok("plugin_load_preset", with({{"step", 1}}));
    CHECK(first.at("preset_name") == "Gentle Master Bus Glue");
    CHECK(s.ok("plugin_load_preset", with({{"step", 1}})).at("preset_name") == "Punchy Synth & Drum");
    CHECK(s.ok("plugin_load_preset", with({{"step", -1}})).at("previous") == "Punchy Synth & Drum");
    CHECK(says(s.refused("plugin_load_preset", with({{"step", 0}})), "1 (next preset)"));
    s.ok("settings_set", {{"path", "favorite_presets"},
                          {"value", json::array({"baccan.compressor/Gentle Master Bus Glue"})}});
    const json listed = s.ok("plugin_list_presets", slot);
    CHECK(listed.at("current") == "Gentle Master Bus Glue");
    CHECK(listed.at("factory").at(0).at("favorite") == true);
    CHECK(listed.at("factory").at(1).at("favorite") == false);
    s.ok("settings_set", {{"path", "randomize_amount"}, {"value", 0.2}});
    CHECK(settings.randomize_amount == 0.2F);
    CHECK(s.ok("plugin_randomize", slot).at("amount") == 0.2F);
}

TEST_CASE("MCP: a renamed factory preset is still found by its old name", "[mcp][audit][presets]") {
    Studio s;
    const json loaded = s.ok("plugin_load", {{"track_id", s.keys}, {"slot_role", "insert_fx"}, {"slot_index", 0},
                                             {"plugin_id", "baccan.compressor"}});
    const std::uint32_t id = loaded.at("instance_id");
    CHECK(s.ok("plugin_load_preset", {{"instance_id", id}, {"preset_name", "Brickwall Safety Limiter"}})
              .at("preset_name") == "Soft Safety Limiter");
    CHECK(s.ok("plugin_load_preset", {{"instance_id", id}, {"preset_name", "Soft Safety Limiter"}})
              .at("preset_name") == "Soft Safety Limiter");
}

TEST_CASE("MCP: the limiter is described, set by name, read, compensated and randomised safely", "[mcp][audit][limiter]") {
    Studio s;
    const json loaded = s.ok("plugin_load", {{"track_id", s.keys}, {"slot_role", "insert_fx"}, {"slot_index", 0},
                                             {"plugin_id", "baccan.limiter"}});
    const std::uint32_t id = loaded.at("instance_id");
    // self-described: every parameter with a name, slug, group, unit, default and formatted value
    const json params = s.resource("baccan://plugins/" + std::to_string(id) + "/parameters").at("parameters");
    REQUIRE(params.size() == 6);
    std::vector<std::string> slugs;
    for (const json& p : params) {
        CHECK_FALSE(p.at("name").get<std::string>().empty());
        CHECK_FALSE(p.at("group").get<std::string>().empty());
        CHECK(p.contains("unit"));
        CHECK(p.contains("default_normalized"));
        slugs.push_back(p.at("slug"));
    }
    CHECK(std::ranges::find(slugs, "ceiling") != slugs.end());
    CHECK(std::ranges::find(slugs, "input_gain") != slugs.end());
    // by name, with the value as it shows it; a switch by its label
    CHECK(s.ok("plugin_set_param", {{"instance_id", id}, {"param_name", "ceiling"}, {"value_text", "-3 dBTP"}})
              .at("display") == "-3.0 dBTP");
    CHECK(s.ok("plugin_set_param", {{"instance_id", id}, {"param_name", "auto_release"}, {"value_text", "Off"}})
              .at("display") == "Off");
    s.ok("plugin_set_params_batch", {{"instance_id", id}, {"params", {{"input_gain", "+6 dB"}, {"release", "50 ms"}}}});
    // typed values are exact: the generic reader would land on the nearest step of the display
    CHECK(s.ok("plugin_set_param", {{"instance_id", id}, {"param_name", "look_ahead"}, {"value_text", "5 ms"}})
              .at("display") == "5.0 ms");
    CHECK(s.ok("plugin_set_param", {{"instance_id", id}, {"param_name", "look_ahead"}, {"value_text", "2.3 ms"}})
              .at("display") == "2.3 ms");
    const json preset = s.ok("plugin_load_preset", {{"instance_id", id}, {"preset_name", "Streaming (-1 dBTP)"}});
    CHECK(preset.at("preset_name") == "Streaming (-1 dBTP)");
    s.ok("command_undo", json::object()); // the preset is one undo step
    // Randomise moves the release and the stereo link only (not the ceiling, the input gain, the
    // look-ahead or the Auto switch)
    CHECK(s.ok("plugin_randomize", {{"track_id", s.keys}, {"slot_index", 0}, {"amount", 0.5}, {"seed", 7}})
              .at("parameters_changed") == 2);
    // the latency the look-ahead adds is compensated: 1.5 ms by default, 5 ms at the top
    s.ok("plugin_set_param", {{"instance_id", id}, {"param_name", "look_ahead"}, {"normalized_value", 1.0}});
    (void)s.engine.graph().poll_latency_changes();
    const json summary = s.resource("baccan://project/summary");
    const auto rate = summary.at("engine").at("sample_rate").get<double>();
    CHECK(summary.at("engine").at("pdc_latency_samples") == static_cast<std::uint32_t>(std::lround(0.005 * (rate > 0.0 ? rate : 48000.0))));
    // its readings: ceiling, reductions, the over lamp, the latency, bypass
    const json r = s.ok("analyzer_read", {{"instance_id", id}, {"reset", true}});
    CHECK(r.at("kind") == "limiter");
    CHECK(std::fabs(r.at("ceiling_dbtp").get<double>() + 3.0) <= 0.05); // as typed, within what it shows
    CHECK(r.at("over") == false);
    CHECK(r.at("overs") == 0);
    CHECK(r.at("safety_clips") == 0);
    CHECK(r.at("gain_reduction_db").at("max") == 0.0);
    CHECK(r.at("lookahead_ms") == 5.0);
    CHECK(r.at("latency_samples").get<int>() > 0);
    CHECK(r.at("reset") == true);
    CHECK(says(s.refused("analyzer_read", {{"instance_id", id}, {"reset", "yes"}}), "true or false"));
    s.ok("plugin_set_bypass", {{"track_id", s.keys}, {"slot_index", 0}, {"bypassed", true}});
    CHECK(s.ok("analyzer_read", {{"instance_id", id}}).at("bypassed") == true);
    (void)s.engine.graph().poll_latency_changes();
    CHECK(s.resource("baccan://project/summary").at("engine").at("pdc_latency_samples") == 0);
}

TEST_CASE("MCP: one clip plays alone, or the whole song", "[mcp][audit]") {
    Studio s;
    const auto scope = [&] {
        const json r = s.request("resources/read", {{"uri", "baccan://project/summary"}});
        return json::parse(r.at("result").at("contents").at(0).at("text").get<std::string>()).at("play_scope");
    };
    CHECK(scope().at("scope") == "song");
    CHECK(says(s.refused("transport_set_play_scope", json::object()), "scope"));
    CHECK(says(s.refused("transport_set_play_scope", {{"scope", "clip"}}), "clip_id"));
    CHECK(says(s.refused("transport_set_play_scope", {{"scope", "clip"}, {"track_id", 999}, {"clip_id", s.clip}}),
               "no track"));
    CHECK(says(s.refused("transport_set_play_scope", {{"scope", "clip"}, {"track_id", s.keys}, {"clip_id", 999}}),
               "no clip"));
    CHECK(says(s.refused("transport_set_play_scope", {{"scope", "song"}, {"track_id", s.keys}}), "takes no"));
    const json alone = s.ok("transport_set_play_scope",
                            {{"scope", "clip"}, {"track_id", s.keys}, {"clip_id", s.clip}});
    CHECK(alone.at("play_scope").at("end_beat") == 8.0);
    CHECK(scope().at("clip_id") == s.clip);
    s.ok("clip_set_muted",
         {{"clips", json::array({json{{"track_id", s.keys}, {"clip_id", s.clip}}})}, {"muted", true}});
    CHECK(scope().at("scope") == "song"); // a muted clip cannot play alone
    CHECK(says(s.refused("transport_set_play_scope", {{"scope", "clip"}, {"track_id", s.keys}, {"clip_id", s.clip}}),
               "muted"));
    s.ok("transport_set_play_scope", {{"scope", "song"}});
}

TEST_CASE("MCP: panic, preview, extensions, recovery and meter readings", "[mcp][audit]") {
    const baccan::test::TempDir dir{"mcp-app"};
    Studio s;
    const json silenced = s.ok("transport_panic", json::object()).at("tracks");
    CHECK(std::ranges::any_of(silenced, [&](const json& t) { return t == s.keys; }));
    CHECK(std::ranges::none_of(silenced, [&](const json& t) { return t == s.audio; }));
    s.refused("transport_panic", {{"track_id", s.audio}});
    const std::string file = step_wav(dir.path / "p.wav", 0, 4800);
    CHECK(s.ok("audio_preview", {{"path", file}}).at("seconds") == 0.1);
    s.ok("audio_preview", {{"stop", true}});
    CHECK(says(s.refused("audio_preview", json::object()), "give one of"));
    const json made = s.ok("clip_create_audio", {{"track_id", s.audio}, {"audio_path", file}, {"start_beat", 0}});
    s.ok("audio_preview", {{"track_id", s.audio}, {"clip_id", made.at("clip_id")}, {"end", 1000}});
    CHECK(says(s.refused("plugin_scan", {{"action", "start"}}), "window"));
    CHECK(says(s.refused("extension_action_run", {{"id", "x"}}), "not available"));
    CHECK(says(s.refused("autosave_discard", {{"all", true}}), "not available"));

    // An action that sends a command back must not lock the server up.
    baccan::ai::AppHost host;
    bool ran = false;
    host.extension_actions = [] { return std::vector<baccan::ai::ExtensionActionInfo>{{"hello", "Hello"}}; };
    host.run_extension_action = [&](const std::string&) {
        s.ok("marker_add", {{"beat", 1}, {"name", "from the extension"}});
        ran = true;
        return true;
    };
    host.config_dir = [&] { return dir.path; };
    s.mcp.set_app_host(host);
    CHECK(s.resource("baccan://extensions").at("actions").at(0).at("id") == "hello");
    s.ok("extension_action_run", {{"id", "hello"}});
    CHECK(ran);
    CHECK(says(s.refused("extension_action_run", {{"id", "bye"}}), "hello"));

    core::ProjectModel left = core::make_empty_project();
    left.title = "Left behind";
    constexpr long kGone = 2000000000L; // no such process
    REQUIRE(core::write_autosave(dir.path, kGone, left, dir.path / "old.baccan"));
    const json listed = s.resource("baccan://autosaves").at("autosaves");
    REQUIRE(listed.size() == 1);
    CHECK(listed.at(0).at("pid") == kGone);
    CHECK(says(s.refused("autosave_recover", {{"pid", kGone}}), "unsaved changes"));
    s.ok("autosave_recover", {{"pid", kGone}, {"discard_changes", true}});
    CHECK(s.bus.model().title == "Left behind");
    CHECK(s.resource("baccan://autosaves").at("autosaves").empty());
    REQUIRE(core::write_autosave(dir.path, kGone, left, {}));
    CHECK(s.ok("autosave_discard", {{"pid", kGone}}).at("discarded").size() == 1);

    const std::uint32_t track = s.bus.create_track(core::TrackCategory::Instrument, "Metered");
    s.ok("plugin_load", {{"track_id", track}, {"slot_role", "insert_fx"}, {"slot_index", 0},
                         {"plugin_id", "baccan.meter"}});
    const std::uint32_t meter = s.bus.model().find_track(track)->inserts[0]->instance_id;
    const json reading = s.ok("analyzer_read", {{"instance_id", meter}});
    CHECK(reading.at("left").at("overs") == 0);
    CHECK(says(s.refused("analyzer_read", {{"instance_id", 987654}}), "audio_analyze"));
    CHECK(says(s.refused("analyzer_read", {{"instance_id", meter}, {"reset", true}}), "Reset parameter"));

    // The Bus Compressor's editor readings: both reductions, the detector, the output's peaks and loudness.
    s.ok("plugin_load", {{"track_id", track}, {"slot_role", "insert_fx"}, {"slot_index", 1},
                         {"plugin_id", "baccan.compressor"}});
    const std::uint32_t comp = s.bus.model().find_track(track)->inserts[1]->instance_id;
    const json dyn = s.ok("analyzer_read", {{"instance_id", comp}, {"reset", true}});
    CHECK(dyn.at("kind") == "compressor");
    CHECK(dyn.at("detector").at("source") == "input");
    CHECK(dyn.at("compressor_reduction_db").at("max") == 0.0);
    CHECK(dyn.at("soft_limiter_reduction_db").contains("on"));
    CHECK(dyn.at("reset") == true);
    CHECK(says(s.refused("analyzer_read", {{"instance_id", comp}, {"reset", "yes"}}), "true or false"));
}

// ---- Background activity (docs/ACTIVITY.md) -------------------------------------------------------

namespace {

/// A client of the Unix socket that sends one line and waits for one reply on its own thread.
class SocketCall {
public:
    SocketCall(const std::filesystem::path& socket, const json& request) {
        thread_ = std::thread([this, socket, line = request.dump() + "\n"]() {
            const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
            sockaddr_un addr{};
            addr.sun_family = AF_UNIX;
            std::strncpy(addr.sun_path, socket.c_str(), sizeof(addr.sun_path) - 1);
            if (fd < 0 || ::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
                done_ = true;
                return;
            }
            (void)::send(fd, line.data(), line.size(), MSG_NOSIGNAL);
            std::string got;
            char c = 0;
            while (::recv(fd, &c, 1, 0) == 1 && c != '\n') {
                got.push_back(c);
            }
            ::close(fd);
            {
                const std::scoped_lock lock(mutex_);
                reply_ = got;
            }
            done_ = true;
        });
    }
    SocketCall(const SocketCall&) = delete;
    SocketCall& operator=(const SocketCall&) = delete;
    ~SocketCall() {
        if (thread_.joinable()) {
            thread_.join();
        }
    }
    [[nodiscard]] bool answered() const { return done_.load(); }
    json reply() {
        thread_.join();
        const std::scoped_lock lock(mutex_);
        return json::parse(reply_, nullptr, false);
    }

private:
    std::thread thread_;
    std::atomic<bool> done_{false};
    std::mutex mutex_;
    std::string reply_;
};

/// Pumps the main-thread queue until `n` requests ran (the UI loop's part), or gives up.
std::size_t pump_until(baccan::ai::McpServer& mcp, std::size_t n) {
    std::size_t ran = 0;
    for (int i = 0; i < 400 && ran < n; ++i) {
        ran += mcp.pump_main_thread_requests();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return ran;
}

const json* job_of_kind(const json& activity, const std::string& kind) {
    for (const json& j : activity.at("jobs")) {
        if (j.at("kind") == kind) {
            return &j;
        }
    }
    return nullptr;
}

} // namespace

TEST_CASE("MCP: what runs in the background is listed and can be cancelled", "[mcp][audit][activity]") {
    core::JobRegistry::global().clear();
    Studio s;
    const json listed = s.request("resources/list", json::object())["result"]["resources"];
    CHECK(std::ranges::any_of(listed, [](const json& r) { return r.at("uri") == "baccan://activity"; }));
    json idle = s.resource("baccan://activity");
    CHECK_FALSE(idle.at("busy").get<bool>());
    CHECK(idle.at("summary") == "idle");
    CHECK(idle.at("jobs").empty());

    std::atomic<bool> stop{false};
    auto scan = core::JobRegistry::global().start("plugin_scan", "Scanning plugins", "Vital.clap",
                                                  [&stop] { stop = true; });
    scan.set_progress(0.25F);
    auto save = core::JobRegistry::global().start("project_save", "Saving project");
    json busy = s.resource("baccan://activity");
    CHECK(busy.at("busy").get<bool>());
    CHECK(busy.at("running") == 2);
    CHECK(busy.at("summary") == "2 background actions");
    const json* listed_scan = job_of_kind(busy, "plugin_scan");
    REQUIRE(listed_scan != nullptr);
    CHECK(listed_scan->at("cancellable").get<bool>());
    CHECK(listed_scan->at("detail") == "Vital.clap");
    CHECK(listed_scan->at("progress").get<double>() == 0.25);
    CHECK(job_of_kind(busy, "project_save")->at("progress").is_null());

    CHECK(says(s.refused("activity_cancel", {{"id", 987654}}), "no job has id"));
    CHECK(says(s.refused("activity_cancel", {{"id", save.id()}}), "cannot be cancelled"));
    CHECK(says(s.refused("activity_cancel", json::object()), "id is required"));
    const json cancelled = s.ok("activity_cancel", {{"id", scan.id()}});
    CHECK(cancelled.at("id") == scan.id());
    CHECK(stop.load());
    CHECK(job_of_kind(s.resource("baccan://activity"), "plugin_scan")->at("cancel_requested").get<bool>());
    scan.cancelled();
    save.fail("disk full");
    const json after = s.resource("baccan://activity");
    CHECK_FALSE(after.at("busy").get<bool>());
    CHECK(job_of_kind(after, "plugin_scan")->at("state") == "cancelled");
    CHECK(job_of_kind(after, "project_save")->at("state") == "failed");
    CHECK(job_of_kind(after, "project_save")->at("message") == "disk full");
    CHECK(says(s.refused("activity_cancel", {{"id", scan.id()}}), "already ended"));
    core::JobRegistry::global().clear();
}

TEST_CASE("MCP: a slow tool answers later without holding the UI thread", "[mcp][audit][activity]") {
    core::JobRegistry::global().clear();
    const baccan::test::TempDir dir{"mcp-activity"};
    Studio s;
    s.ok("clip_set_length", {{"track_id", s.keys}, {"clip_id", s.clip}, {"length_beats", 4}});
    std::mutex m;
    std::vector<std::function<void()>> background; // run when the test says so
    std::vector<std::function<void()>> after_frame;
    s.mcp.set_task_runners([&](std::function<void()> work) { const std::scoped_lock l(m); background.push_back(std::move(work)); },
                           [&](std::function<void()> work) { const std::scoped_lock l(m); after_frame.push_back(std::move(work)); });
    s.mcp.set_main_thread_dispatch(true);
    const std::filesystem::path sock = dir.path / "m.sock";
    REQUIRE(s.mcp.start_unix_socket_server(sock));

    // export_mix renders a project of Baccan's own devices on a worker: the UI thread is free at once.
    const std::string file = (dir.path / "later.wav").string();
    {
        SocketCall call(sock, {{"jsonrpc", "2.0"}, {"id", 7}, {"method", "tools/call"},
                               {"params", {{"name", "export_mix"}, {"arguments", {{"path", file}}}}}});
        REQUIRE(pump_until(s.mcp, 1) == 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK_FALSE(call.answered()); // the reply waits for the render, the UI thread does not
        const json now = s.resource("baccan://activity");
        const json* job = job_of_kind(now, "export_mix");
        REQUIRE(job != nullptr);
        CHECK(job->at("state") == "running");
        CHECK_FALSE(job->at("on_ui_thread").get<bool>());
        REQUIRE(background.size() == 1);
        std::thread worker(std::move(background.front()));
        background.clear();
        worker.join();
        const json reply = call.reply();
        CHECK(reply.at("id") == 7);
        CHECK_FALSE(reply.at("result").at("isError").get<bool>());
        CHECK(reply.at("result").at("structuredContent").at("path") == file);
        CHECK(std::filesystem::file_size(file) > 1000);
        CHECK(job_of_kind(s.resource("baccan://activity"), "export_mix")->at("state") == "done");
    }

    // While a project is being opened, tool calls wait; resources stay readable.
    bool opening = true;
    s.mcp.set_tool_call_hold([&opening] { return opening; });
    {
        SocketCall read(sock, {{"jsonrpc", "2.0"}, {"id", 8}, {"method", "resources/read"},
                               {"params", {{"uri", "baccan://activity"}}}});
        REQUIRE(pump_until(s.mcp, 1) == 1);
        CHECK(read.reply().at("result").contains("contents"));
    }
    {
        const std::uint32_t before = static_cast<std::uint32_t>(s.bus.model().tracks.size());
        SocketCall edit(sock, {{"jsonrpc", "2.0"}, {"id", 9}, {"method", "tools/call"},
                               {"params", {{"name", "track_create"}, {"arguments", {{"name", "Later"}, {"kind", "audio"}}}}}});
        CHECK(pump_until(s.mcp, 1) == 0); // held
        CHECK(s.bus.model().tracks.size() == before);
        opening = false;
        REQUIRE(pump_until(s.mcp, 1) == 1);
        CHECK_FALSE(edit.reply().at("result").at("isError").get<bool>());
        CHECK(s.bus.model().tracks.size() == before + 1U);
    }

    // Work that must stay on the UI thread waits for a frame; dropped unrun (quitting), the client
    // is told instead of waiting forever.
    {
        SocketCall slow(sock, {{"jsonrpc", "2.0"}, {"id", 10}, {"method", "resources/read"},
                               {"params", {{"uri", "baccan://plugins/catalog"}}}});
        REQUIRE(pump_until(s.mcp, 1) == 1);
        const json now = s.resource("baccan://activity");
        const json* job = job_of_kind(now, "plugin_catalog");
        REQUIRE(job != nullptr);
        CHECK(job->at("on_ui_thread").get<bool>());
        REQUIRE(after_frame.size() == 1);
        after_frame.clear(); // never run
        const json reply = slow.reply();
        REQUIRE(reply.contains("error"));
        CHECK(says(reply.at("error").at("message").get<std::string>(), "abandoned"));
    }
    s.mcp.stop();
    core::JobRegistry::global().clear();
}

TEST_CASE("MCP: Help > Search commands finds a command and the tool that does the same", "[mcp][audit][help]") {
    Studio s;
    const json found = s.ok("help_search_commands", {{"query", "export mp3"}});
    REQUIRE(found.at("count").get<int>() >= 1);
    const json first = found.at("commands").at(0);
    CHECK(first.at("id") == "file.export_audio");
    CHECK(first.at("shortcut") == "Ctrl+E");
    CHECK(first.at("shortcut_works") == "global");
    CHECK(first.at("mcp_tool") == "export_mix");
    CHECK(says(first.at("guide").get<std::string>(), "USER_GUIDE.md#"));
    const json panel = s.ok("help_search_commands", {{"query", "quantize"}, {"category", "Piano Roll"}});
    REQUIRE(panel.at("count").get<int>() >= 1);
    CHECK(panel.at("commands").at(0).at("shortcut_works") == "panel");
    CHECK(s.ok("help_search_commands", json::object()).at("count").get<std::size_t>() ==
          core::builtin_commands().size());
    CHECK(s.ok("help_search_commands", {{"query", "zzzzzz"}}).at("count") == 0);
    CHECK(says(s.refused("help_search_commands", {{"category", "Nowhere"}}), "Timeline"));
    CHECK(says(s.refused("help_search_commands", {{"limit", 0}}), "1 to 200"));
    CHECK(says(s.refused("help_search_commands", {{"query", 3}}), "text"));

    // Every tool the catalogue names exists, so the reference never points at nothing.
    std::set<std::string> offered;
    for (const json& t : s.tools()) {
        offered.insert(t.at("name").get<std::string>());
    }
    for (const core::CommandInfo& c : core::builtin_commands()) {
        if (!c.mcp_tool.empty()) {
            INFO(c.id << " names " << c.mcp_tool);
            CHECK(offered.contains(c.mcp_tool));
        }
    }
}

TEST_CASE("MCP: layouts are listed, renamed and deleted; saving and loading need the window", "[mcp][audit][layouts]") {
    Studio s;
    // Nothing set up (a server alone): every layout tool says so, and nothing reaches a real folder.
    CHECK(says(s.refused("layout_list", json::object()), "not available here"));
    CHECK(says(s.refused("layout_save", {{"name", "Mixing"}}), "not available here"));
    CHECK(s.resource("baccan://layouts").at("available") == false);
    CHECK(s.resource("baccan://window").at("available") == false);

    // A headless session: the files of its settings folder.
    const baccan::test::TempDir dir{"mcp-layouts"};
    auto store = std::make_shared<core::LayoutStore>(dir.path / "layouts");
    baccan::ai::LayoutHost headless;
    headless.list = [store] { return store->list(); };
    headless.rename = [store](const std::string& from, const std::string& to, std::string& why, core::SavedLayout& out) {
        return store->rename(from, to, &why, &out);
    };
    headless.remove = [store](const std::string& name, std::string& why) { return store->remove(name, &why); };
    headless.saved_window = [] { return json{{"width", 1300}, {"height", 850}}; };
    s.mcp.set_layout_host(headless);
    CHECK(s.ok("layout_list", json::object()).at("count") == 0);
    CHECK(s.ok("layout_list", json::object()).at("max") == 50);
    CHECK(says(s.refused("layout_save", {{"name", "Mixing"}}), "application window"));
    CHECK(says(s.refused("layout_load", {{"name", "Mixing"}}), "application window"));
    CHECK(says(s.refused("layout_reset", json::object()), "application window"));

    core::SavedLayout mixing;
    mixing.name = "Mixing";
    mixing.imgui_ini = "[Docking][Data]\n";
    mixing.panels["mixer"].visible = true;
    mixing.panels["browser"].visible = false;
    REQUIRE(store->save(mixing, false));
    const json listed = s.ok("layout_list", json::object());
    REQUIRE(listed.at("layouts").size() == 1);
    CHECK(listed.at("layouts")[0].at("panels_hidden") == json::array({"browser"}));
    const json renamed = s.ok("layout_rename", {{"name", "mixing"}, {"new_name", " Mastering "}});
    CHECK(renamed.at("name") == "Mastering");
    CHECK(renamed.at("file") == "mastering.json");
    CHECK(renamed.at("previous_name") == "mixing");
    CHECK(says(s.refused("layout_rename", {{"name", "Mastering"}, {"new_name", "a/b"}}), "/"));
    CHECK(says(s.refused("layout_rename", {{"name", "Nothing"}, {"new_name", "Other"}}),
               "there is no layout named \"Nothing\"; saved: \"Mastering\""));
    CHECK(says(s.refused("layout_rename", {{"name", "Mastering"}}), "new_name"));
    CHECK(says(s.refused("layout_delete", json::object()), "saved: \"Mastering\""));
    CHECK(s.resource("baccan://layouts").at("layouts")[0].at("name") == "Mastering");
    const json window = s.resource("baccan://window");
    CHECK(window.at("available") == false);
    CHECK(window.at("saved").at("width") == 1300);
    s.ok("layout_delete", {{"name", "MASTERING"}});
    CHECK(says(s.refused("layout_delete", {{"name", "Mastering"}}), "none is saved yet"));
    CHECK(store->list().layouts.empty());

    // With the window: the application's own operations; refusals pass through with their reason.
    std::vector<std::string> calls;
    baccan::ai::LayoutHost app = headless;
    app.save = [&](const std::string& name, bool replace, std::string& why, core::SavedLayout& out) {
        calls.push_back("save " + name + (replace ? " replace" : ""));
        core::SavedLayout l = mixing;
        l.name = name;
        return store->save(l, replace, &why, &out);
    };
    app.load = [&](const std::string& name, std::string& why, core::SavedLayout& out) {
        calls.push_back("load " + name);
        auto found = store->find(name, &why);
        if (found) {
            out = *found;
        }
        return found.has_value();
    };
    app.reset = [&] { calls.push_back("reset"); };
    app.window = [] { return json{{"available", true}, {"width", 1280}, {"height", 800}}; };
    s.mcp.set_layout_host(app);
    s.ok("layout_save", {{"name", "Editing"}});
    CHECK(says(s.refused("layout_save", {{"name", "editing"}}), "replace: true"));
    s.ok("layout_save", {{"name", "editing"}, {"replace", true}});
    CHECK(says(s.refused("layout_save", {{"name", "x"}, {"replace", "yes"}}), "true or false"));
    CHECK(says(s.refused("layout_save", {{"name", ""}}), "give the layout a name"));
    CHECK(says(s.refused("layout_save", {{"name", std::string(65, 'x')}}), "at most 64"));
    const json loaded = s.ok("layout_load", {{"name", "EDITING"}});
    CHECK(loaded.at("name") == "editing");
    CHECK(says(loaded.at("applies").get<std::string>(), "next frame"));
    CHECK(says(s.refused("layout_load", {{"name", "Tracking"}}), "there is no layout named \"Tracking\""));
    s.ok("layout_reset", json::object());
    CHECK(calls == std::vector<std::string>{"save Editing", "save editing", "save editing replace", "save ",
                                            "save " + std::string(65, 'x'), "load EDITING", "load Tracking", "reset"});
    CHECK(s.resource("baccan://window").at("width") == 1280);

    // Over HTTP, as settings: read only.
    const auto over_http = [&](const char* tool, const json& args) {
        const json req{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"}, {"params", {{"name", tool}, {"arguments", args}}}};
        return json::parse(s.mcp.handle_jsonrpc_message(req.dump(), true))["result"];
    };
    CHECK_FALSE(over_http("layout_list", json::object()).value("isError", true));
    const json refused = over_http("layout_delete", {{"name", "editing"}});
    CHECK(refused.value("isError", false));
    CHECK(says(refused["structuredContent"].value("error", std::string{}), "HTTP"));
    CHECK(store->find("editing").has_value());

    // The saved window state belongs to the application: settings_set says where it comes from.
    s.mcp.set_settings_handlers([] { return core::to_json(core::AppSettings{}); },
                                [](const std::string&, std::string&) { return true; });
    CHECK(says(s.refused("settings_set", {{"path", "window.width"}, {"value", 800}}), "baccan://window"));
}

TEST_CASE("MCP: the project's video is set, moved and removed with reasons for every refusal", "[mcp][audit][video]") {
    Studio s;
    CHECK(says(s.refused("video_clear", json::object()), "no video"));
    CHECK(says(s.refused("video_import_sound", json::object()), "no video"));
    CHECK(says(s.refused("video_set", {{"start_beat", 4}}), "give path"));
    CHECK(says(s.refused("video_set", {{"path", "/nonexistent/scene.mp4"}}), "cannot play"));
    CHECK(says(s.refused("video_set", {{"path", ""}}), "video file"));

    // A video already in the project (as a loaded project has it) is placed without reopening it.
    REQUIRE(s.bus.set_video(core::VideoModel{"/films/scene.mp4", 0.0, 0.0, 1.0F}));
    CHECK(says(s.refused("video_set", json::object()), "give what to change"));
    CHECK(says(s.refused("video_set", {{"start_beat", -1}}), "0 or more"));
    CHECK(says(s.refused("video_set", {{"opacity", 2}}), "0 to 1"));
    CHECK(s.ok("video_set", {{"start_beat", 8}, {"offset_seconds", 1.5}}).at("changed") == true);
    CHECK(s.ok("video_set", {{"path", "/films/scene.mp4"}, {"start_beat", 8}}).at("changed") == false);
    const json summary = json::parse(s.request("resources/read", {{"uri", "baccan://project/summary"}})
                                         ["result"]["contents"][0]["text"].get<std::string>());
    CHECK(summary.at("video").at("start_beat") == 8.0);
    CHECK(summary.at("video").at("offset_seconds") == 1.5);
    CHECK(says(s.refused("video_import_sound", json::object()), "no sound"));
    s.ok("video_clear", json::object());
    CHECK_FALSE(s.bus.model().video.has_value());
    s.ok("command_undo", json::object());
    CHECK(s.bus.model().video.has_value());
}

TEST_CASE("MCP: the song's lyrics are pasted, placed and removed with reasons for every refusal",
          "[mcp][audit][lyrics]") {
    Studio s;
    CHECK(says(s.refused("lyrics_set_text", json::object()), "give text"));
    CHECK(says(s.refused("lyrics_set_text", {{"text", 4}}), "must be a string"));
    CHECK(says(s.refused("lyrics_set_text", {{"text", "a"}, {"line_beats", 0}}), "above 0"));
    CHECK(says(s.refused("lyrics_set_text", {{"text", "a"}, {"start_beat", -1}}), "0 or more"));
    CHECK(says(s.refused("lyrics_clear", json::object()), "no lyrics"));
    CHECK(says(s.refused("lyrics_line_update", {{"line_id", 9}}), "no lyrics line 9"));
    CHECK(says(s.refused("lyrics_line_delete", {{"line_id", 9}}), "no lyrics line 9"));
    CHECK(says(s.refused("lyrics_line_add", {{"text", "x"}}), "start_beat"));
    CHECK(says(s.refused("lyrics_line_add", {{"start_beat", 2}, {"text", " "}}), "text"));

    CHECK(s.ok("lyrics_set_text", {{"text", "Prima\nSeconda\n\nTerza"}, {"start_beat", 4}, {"line_beats", 2}})
              .at("lines") == 3);
    CHECK(s.ok("lyrics_set_text", {{"text", "Prima\nSeconda\nTerza"}}).at("changed") == false);
    const json summary = json::parse(s.request("resources/read", {{"uri", "baccan://project/summary"}})
                                         ["result"]["contents"][0]["text"].get<std::string>());
    REQUIRE(summary.at("lyrics").size() == 3);
    CHECK(summary.at("lyrics")[1].at("start_beat") == 6.0);
    const std::uint32_t second = summary.at("lyrics")[1].at("line_id").get<std::uint32_t>();
    CHECK(s.ok("lyrics_line_update", {{"line_id", second}, {"start_beat", 7}, {"text", "Seconda!"}}).at("changed") ==
          true);
    CHECK(s.bus.model().find_lyric_line(second)->text == "Seconda!");
    CHECK(s.bus.model().find_lyric_line(second)->length_beats == 2.0);
    const json added = s.ok("lyrics_line_add", {{"start_beat", 20}, {"text", "Coda"}});
    s.ok("lyrics_line_delete", {{"line_id", added.at("line_id")}});
    CHECK(s.bus.model().lyrics.size() == 3);
    s.ok("lyrics_clear", json::object());
    CHECK(s.bus.model().lyrics.empty());
    s.ok("command_undo", json::object());
    CHECK(s.bus.model().lyrics.size() == 3);
}
