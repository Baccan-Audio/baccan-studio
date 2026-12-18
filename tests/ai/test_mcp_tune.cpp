// Baccan Tune stage 2 over MCP: analyse, read, edit, split, merge, correct, reset (all undoable).
#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "audio/tune_render.hpp"
#include "audio/tune_service.hpp"
#include "core/audio_codecs.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"
#include "../tune/phrase_gen.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <numbers>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

using nlohmann::json;
using Catch::Approx;
using namespace std::chrono_literals;
namespace core = baccan::core;

namespace {

json rpc(baccan::ai::McpServer& mcp, const std::string& method, const json& params) {
    const json req{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}};
    return json::parse(mcp.handle_jsonrpc_message(req.dump()));
}

json call(baccan::ai::McpServer& mcp, const std::string& tool, const json& args) {
    return rpc(mcp, "tools/call", {{"name", tool}, {"arguments", args}})["result"]["structuredContent"];
}

/// Three sung-like notes: A3 + 30 cents, C#4, E4 (4 s, silence between).
std::shared_ptr<core::AudioClipBuffer> melody() {
    const std::uint32_t rate = 48000;
    auto b = std::make_shared<core::AudioClipBuffer>();
    b->sample_rate = rate;
    b->samples_l.assign(rate * 4, 0.0F);
    const auto add = [&](double from, double to, double midi) {
        const double hz = 440.0 * std::exp2((midi - 69.0) / 12.0);
        double phase = 0.0;
        for (auto i = static_cast<std::size_t>(from * rate); i < static_cast<std::size_t>(to * rate); ++i) {
            phase += 2.0 * std::numbers::pi * hz / rate;
            b->samples_l[i] = static_cast<float>(0.4 * std::sin(phase) + 0.15 * std::sin(2.0 * phase));
        }
    };
    add(0.2, 1.1, 57.3);
    add(1.4, 2.3, 61.0);
    add(2.6, 3.7, 64.0);
    b->samples_r = b->samples_l;
    return b;
}

} // namespace

TEST_CASE("MCP Baccan Tune tools", "[mcp][tune]") {
    const auto cache = std::filesystem::temp_directory_path() / "baccan_tune_mcp_test";
    std::filesystem::remove_all(cache);
    baccan::audio::TuneService::Options options;
    options.cache_dir = cache;
    baccan::audio::TuneService service(options);
    baccan::audio::set_offline_tune_options(options); // without a live renderer, syncing renders

    baccan::audio::AudioEngine engine;
    core::CommandBus bus(core::make_empty_project());
    bus.set_change_listener([&engine](const core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());
    baccan::ai::McpServer mcp(bus, engine);
    mcp.set_tune_service(&service);

    const auto track = bus.create_track(core::TrackCategory::Audio, "Voice");
    const auto clip = bus.create_audio_clip(track, "take", 0.0, 8.0, "", melody());
    const json ref{{"track_id", track}, {"clip_id", clip}};
    const auto with = [&](json extra) {
        extra.update(ref);
        return extra;
    };
    const std::string uri = "baccan://tune/" + std::to_string(track) + "/" + std::to_string(clip);
    const auto read = [&] {
        return json::parse(rpc(mcp, "resources/read", {{"uri", uri}})["result"]["contents"][0]["text"].get<std::string>());
    };

    std::string names;
    const json listed = rpc(mcp, "tools/list", json::object());
    for (const auto& t : listed["result"]["tools"]) {
        names += t["name"].get<std::string>() + " ";
    }
    for (const char* n : {"tune_analyze", "tune_get_notes", "tune_set_note", "tune_split_note", "tune_merge_notes",
                          "tune_correct", "tune_reset", "tune_cancel", "tune_open_editor"}) {
        CHECK(names.find(std::string(n) + " ") != std::string::npos);
    }
    CHECK(rpc(mcp, "resources/list", json::object()).dump().find("baccan://tune/{track_id}/{clip_id}") !=
          std::string::npos);

    // Before the analysis: no notes, edits refused, reading starts nothing.
    CHECK(read()["analysis"]["state"] == "none");
    CHECK(read()["notes"].empty());
    CHECK(service.status(bus.model().find_clip(track, clip)->audio_buffer, 1.0).state ==
          baccan::audio::TuneState::None);
    const auto refused = call(mcp, "tune_set_note", with({{"note_id", 1}, {"offset_cents", 10}}));
    CHECK_FALSE(refused["ok"].get<bool>());
    CHECK(refused["error"]["code"] == "not_analysed");

    const std::size_t undo_before = bus.undo_count();
    const auto started = call(mcp, "tune_analyze", ref);
    REQUIRE(started["ok"].get<bool>());
    REQUIRE(service.wait_idle(30s));
    const json ready = read();
    REQUIRE(ready["analysis"]["state"] == "ready");
    REQUIRE(ready["notes"].size() == 3);
    CHECK(ready["render"]["state"] == "not_edited");
    CHECK(ready["render"]["up_to_date"] == true);
    CHECK(ready["edited"] == false);
    CHECK(ready["notes"][0]["name"].get<std::string>().rfind("A3 +", 0) == 0);
    CHECK(ready["notes"][1]["pitch"].get<double>() == Approx(61.0).margin(0.05));
    CHECK(ready["notes"][0]["start_beat"].get<double>() == Approx(0.4).margin(0.1));
    CHECK(bus.undo_count() == undo_before); // analysing changes nothing
    CHECK(bus.model().find_clip(track, clip)->pitch_edit == nullptr);

    // One note to an absolute pitch: one undo step.
    const auto set = call(mcp, "tune_set_note", with({{"note_id", 1}, {"pitch", "B3"}, {"vibrato", 0.5},
                                                      {"formant_cents", 100}, {"gain_db", -3}}));
    REQUIRE(set["ok"].get<bool>());
    CHECK(set["notes"].size() == 1);
    CHECK(set["notes"][0]["name"] == "B3");
    CHECK(set["notes"][0]["vibrato"].get<double>() == Approx(0.5));
    CHECK(set["edited"] == true);
    CHECK(set["render"]["state"] == "ready");
    CHECK(set["render"]["up_to_date"] == true);
    CHECK(bus.undo_count() == undo_before + 1);
    REQUIRE(bus.undo());
    CHECK(bus.model().find_clip(track, clip)->pitch_edit == nullptr);
    REQUIRE(bus.redo());

    // Several notes, relative moves; scale steps follow the clip scale.
    REQUIRE(call(mcp, "tune_correct", with({{"key", "A"}, {"scale", "major"}}))["ok"].get<bool>());
    const auto steps = call(mcp, "tune_set_note", with({{"note_ids", {2, 3}}, {"scale_steps", 1}}));
    REQUIRE(steps["ok"].get<bool>());
    CHECK(steps["notes"][0]["pitch"].get<double>() == Approx(62.0)); // C#4 -> D4 in A major
    CHECK(steps["notes"][1]["pitch"].get<double>() == Approx(66.0)); // E4 -> F#4
    const auto moved = call(mcp, "tune_set_note", with({{"note_id", 3}, {"move_s", 0.1}}));
    CHECK(moved["notes"][0]["start_s"].get<double>() ==
          Approx(moved["notes"][0]["source_start_s"].get<double>() + 0.1));
    const auto resized = call(mcp, "tune_set_note", with({{"note_id", 3}, {"end_s", 3.9}}));
    CHECK(resized["notes"][0]["end_s"].get<double>() == Approx(3.9));

    // Correct: pull the flat first note fully into the scale and remove drift.
    REQUIRE(call(mcp, "tune_set_note", with({{"note_id", 1}, {"reset", true}}))["ok"].get<bool>());
    const auto corrected = call(mcp, "tune_correct", with({{"note_ids", {1}}, {"amount", 1.0}, {"drift", 1.0}}));
    REQUIRE(corrected["ok"].get<bool>());
    CHECK(corrected["notes"][0]["pitch"].get<double>() == Approx(57.0));
    CHECK(corrected["notes"][0]["drift"].get<double>() == 0.0);

    // Split by timeline beat (120 BPM: 1.9 s = beat 3.8), merge again.
    const auto split = call(mcp, "tune_split_note", with({{"note_id", 2}, {"at_beat", 3.8}}));
    REQUIRE(split["ok"].get<bool>());
    const auto new_id = split["new_note_id"].get<std::uint32_t>();
    CHECK(split["pitches_remeasured"] == true);
    CHECK(read()["notes"].size() == 4);
    CHECK(split["notes"][0]["end_s"].get<double>() == Approx(1.9));
    CHECK_FALSE(call(mcp, "tune_merge_notes", with({{"note_ids", {1, new_id}}}))["ok"].get<bool>());
    const auto merged = call(mcp, "tune_merge_notes", with({{"note_ids", {2, new_id}}}));
    REQUIRE(merged["ok"].get<bool>());
    CHECK(merged["note_id"] == 2);
    CHECK(read()["notes"].size() == 3);

    // Bad input is refused without touching the project.
    const auto revision = bus.revision();
    for (const auto& [tool, args] : std::vector<std::pair<std::string, json>>{
             {"tune_set_note", with({{"note_id", 99}, {"offset_cents", 1}})},
             {"tune_set_note", with({{"note_id", 1}, {"pitch", "H9"}})},
             {"tune_set_note", with({{"note_ids", {1, 2}}, {"start_s", 0.0}})},
             {"tune_set_note", with({{"note_id", 1}})},
             {"tune_set_note", with({{"note_id", "one"}, {"gain_db", 1}})},
             {"tune_split_note", with({{"note_id", 1}, {"at_s", 99.0}})},
             {"tune_split_note", with({{"note_id", 1}})},
             {"tune_correct", with({{"scale", "klingon"}})},
             {"tune_correct", with(json::object())},
             {"tune_correct", with({{"note_ids", "all"}, {"amount", 1.0}})},
             {"tune_reset", with({{"note_ids", "all"}})},
             {"tune_analyze", json{{"track_id", track}, {"clip_id", 999}}},
             {"tune_analyze", json{{"track_id", "x"}}},
             {"tune_cancel", ref},
             {"tune_open_editor", ref}}) {
        INFO(tool << " " << args.dump());
        CHECK_FALSE(call(mcp, tool, args)["ok"].get<bool>());
    }
    CHECK(bus.revision() == revision);
    CHECK(rpc(mcp, "resources/read", {{"uri", "baccan://tune/1/999"}}).contains("error"));
    CHECK(rpc(mcp, "resources/read", {{"uri", "baccan://tune/abc"}}).contains("error"));

    // The app hook.
    std::uint32_t opened = 0;
    std::vector<std::uint32_t> shown;
    mcp.set_tune_editor_opener([&](std::uint32_t, std::uint32_t c, const std::vector<std::uint32_t>& ids) {
        opened = c;
        shown = ids;
    });
    CHECK(call(mcp, "tune_open_editor", with({{"note_ids", {2, 1}}}))["ok"].get<bool>());
    CHECK(opened == clip);
    CHECK(shown == std::vector<std::uint32_t>{1, 2});

    // Reset everything: the notes come from the analysis again; undo brings the edits back.
    REQUIRE(call(mcp, "tune_reset", ref)["ok"].get<bool>());
    CHECK(bus.model().find_clip(track, clip)->pitch_edit == nullptr);
    CHECK(read()["notes"].size() == 3);
    REQUIRE(call(mcp, "command_undo", json::object())["ok"].get<bool>());
    CHECK(bus.model().find_clip(track, clip)->pitch_edit != nullptr);
    std::filesystem::remove_all(cache);
}

TEST_CASE("MCP Baccan Tune reports the live render and saves what the clip plays", "[mcp][tune]") {
    const auto dir = std::filesystem::temp_directory_path() / "baccan_tune_mcp_live_test";
    std::filesystem::remove_all(dir);
    baccan::audio::TuneService::Options options;
    options.cache_dir = dir / "cache";
    baccan::audio::TuneService service(options);
    baccan::audio::set_offline_tune_options(options);
    baccan::audio::TuneRenderService renderer(service);

    baccan::audio::AudioEngine engine;
    engine.set_tune_renderer(&renderer);
    core::CommandBus bus(core::make_empty_project());
    bus.set_change_listener([&engine](const core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());
    baccan::ai::McpServer mcp(bus, engine);
    mcp.set_tune_service(&service);
    mcp.set_tune_renderer(&renderer);
    mcp.set_sample_dir_provider([&] { return dir / "samples"; }, [] {});

    const auto track = bus.create_track(core::TrackCategory::Audio, "Voice");
    const auto clip = bus.create_audio_clip(track, "take", 0.0, 8.0, "", melody());
    const json ref{{"track_id", track}, {"clip_id", clip}};
    REQUIRE(call(mcp, "tune_analyze", ref)["ok"].get<bool>());
    REQUIRE(service.wait_idle(30s));

    json args = ref;
    args.update({{"note_id", 2}, {"offset_cents", 300}});
    const json set = call(mcp, "tune_set_note", args);
    REQUIRE(set["ok"].get<bool>());
    CHECK(set["render"].contains("progress"));
    json state;
    for (int i = 0; i < 400; ++i) {
        state = call(mcp, "tune_get_notes", ref)["render"];
        if (state["up_to_date"].get<bool>()) {
            break;
        }
        std::this_thread::sleep_for(5ms);
    }
    CHECK(state["state"] == "ready");
    CHECK(state["up_to_date"] == true);

    const json saved = call(mcp, "clip_save_sample", ref);
    INFO(saved.dump());
    REQUIRE(saved["ok"].get<bool>());
    const auto file = core::load_audio_file(saved["path"].get<std::string>());
    REQUIRE(file != nullptr);
    const core::ClipModel& model = *bus.model().find_clip(track, clip);
    const auto expected = baccan::audio::render_tuned_audio(model, bus.model().transport.tempo_map());
    REQUIRE(expected != nullptr);
    double against_edit = 0.0;
    double against_original = 0.0;
    for (std::size_t i = 0; i < file->frame_count(); ++i) {
        against_edit = std::max(against_edit, std::fabs(static_cast<double>(file->samples_l[i] - expected->samples_l[i])));
        against_original = std::max(
            against_original, std::fabs(static_cast<double>(file->samples_l[i] - model.audio_buffer->samples_l[i])));
    }
    CHECK(against_edit < 1e-4);
    CHECK(against_original > 0.1);
    engine.set_tune_renderer(nullptr);
    std::filesystem::remove_all(dir);
}

TEST_CASE("MCP Baccan Tune harmony: suggest, create tracks, undo", "[mcp][tune][harmony]") {
    const auto dir = std::filesystem::temp_directory_path() /
                     ("baccan_tune_mcp_harmony_" + std::to_string(::getpid()));
    std::filesystem::remove_all(dir);
    baccan::audio::TuneService::Options options;
    options.cache_dir = dir;
    baccan::audio::TuneService service(options);
    baccan::audio::set_offline_tune_options(options); // without a live renderer, syncing renders

    baccan::audio::AudioEngine engine;
    core::CommandBus bus(core::make_empty_project());
    bus.set_change_listener([&engine](const core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());
    baccan::ai::McpServer mcp(bus, engine);
    mcp.set_tune_service(&service);

    const auto track = bus.create_track(core::TrackCategory::Audio, "Voice");
    const auto clip = bus.create_audio_clip(track, "take", 0.0, 8.0, "", melody()); // A3+30c C#4 E4
    const json ref{{"track_id", track}, {"clip_id", clip}};
    const auto with = [&](json extra) {
        extra.update(ref);
        return extra;
    };
    const auto refused = [&](const json& args) {
        const std::size_t undo = bus.undo_count();
        const json got = call(mcp, "tune_create_harmony", args);
        INFO(got.dump());
        CHECK_FALSE(got["ok"].get<bool>());
        CHECK(bus.undo_count() == undo);
        return got["ok"].get<bool>() ? std::string() : got["error"]["code"].get<std::string>();
    };

    std::string names;
    const json listed = rpc(mcp, "tools/list", json::object());
    for (const auto& t : listed["result"]["tools"]) {
        names += t["name"].get<std::string>() + " ";
    }
    CHECK(names.find("tune_suggest_harmony ") != std::string::npos);
    CHECK(names.find("tune_create_harmony ") != std::string::npos);

    // Before the analysis: nothing to build on.
    const json early = call(mcp, "tune_suggest_harmony", ref);
    REQUIRE(early["ok"].get<bool>());
    CHECK(early["suggested"].is_null());
    CHECK(early.contains("hint"));
    CHECK(early["presets"].size() >= 5);
    CHECK(refused(with({{"preset", "third_above"}, {"key", "A"}, {"scale", "major"}})) == "not_analysed");
    CHECK(service.status(bus.model().find_clip(track, clip)->audio_buffer, 1.0).state ==
          baccan::audio::TuneState::None); // suggesting starts nothing

    REQUIRE(call(mcp, "tune_analyze", ref)["ok"].get<bool>());
    REQUIRE(service.wait_idle(30s));
    // Three notes name no key: it must be given.
    CHECK(refused(with({{"preset", "third_above"}})) == "no_key");
    CHECK(refused(with({{"preset", "third_above"}, {"key", "A"}})) == "no_key");
    CHECK(refused(ref) == "bad_request");
    CHECK(refused(with({{"preset", "nope"}})) == "bad_request");
    CHECK(refused(with({{"preset", "third_above"}, {"voices", {"third_up"}}})) == "bad_request");
    CHECK(refused(with({{"voices", json::array()}})) == "bad_request");
    CHECK(refused(with({{"voices", {"sideways"}}})) == "bad_request");
    CHECK(refused(with({{"voices", {{{"steps", 2}, {"semitones", 3}}}}})) == "bad_request");
    CHECK(refused(with({{"voices", {{{"steps", 2000000000}}}}})) == "bad_request");
    CHECK(refused(with({{"voices", {{{"interval", "third_up"}, {"pan", "left"}}}}, {"key", "A"}, {"scale", "major"}})) ==
          "bad_request");
    CHECK(refused(with({{"voices", {{{"interval", "third_up"}, {"pan", 4}}}}, {"key", "A"}, {"scale", "major"}})) ==
          "bad_request");
    CHECK(refused(with({{"preset", "third_above"}, {"key", "H"}, {"scale", "major"}})) == "bad_request");
    CHECK(refused(with({{"preset", "third_above"}, {"key", "A"}, {"scale", "chromatic"}})) == "bad_key");
    CHECK(refused(with({{"preset", "third_above"}, {"key", "A"}, {"scale", "major"}, {"follow_chords", 1}})) ==
          "bad_request");
    CHECK(refused(with({{"preset", "third_above"}, {"key", "A"}, {"scale", "major"}, {"seed", -1}})) ==
          "bad_request");
    CHECK(refused({{"track_id", track}, {"clip_id", 999}, {"preset", "third_above"}}) == "not_an_audio_clip");

    // Octaves move in parallel: they need no key.
    const json octaves = call(mcp, "tune_create_harmony", with({{"preset", "octaves"}}));
    INFO(octaves.dump());
    REQUIRE(octaves["ok"].get<bool>());
    CHECK(octaves["key"].is_null());
    CHECK(octaves["voices"].size() == 2);
    REQUIRE(call(mcp, "command_undo", json::object())["ok"].get<bool>());

    // With a given key: A3 C#4 E4 in A major get C#4 E4 G#4 above and A2.. an octave below.
    const std::size_t undo = bus.undo_count();
    const json made = call(mcp, "tune_create_harmony",
                           with({{"voices",
                                  {{{"interval", "third_up"}, {"gain_db", -4}, {"pan", 0.5}},
                                   {{"semitones", -12}, {"name", "low"}}}},
                                 {"key", "A"},
                                 {"scale", "major"},
                                 {"timing_ms", 0},
                                 {"pitch_cents", 0}}));
    INFO(made.dump());
    REQUIRE(made["ok"].get<bool>());
    CHECK(bus.undo_count() == undo + 1);
    CHECK(made["key"]["source"] == "argument");
    CHECK(made["notes"] == 3);
    CHECK_FALSE(made.contains("group_track_id"));
    REQUIRE(made["voices"].size() == 2);
    CHECK(made["voices"][0]["interval"] == "third_up");
    CHECK(made["voices"][0]["track_name"] == "Voice (third above)");
    CHECK(made["voices"][1]["interval"] == "-12st");
    CHECK(made["voices"][1]["track_name"] == "Voice (low)");
    CHECK(made["voices"][0]["render"]["up_to_date"] == true); // rendered while the engine synchronised
    const json third{{"track_id", made["voices"][0]["track_id"]}, {"clip_id", made["voices"][0]["clip_id"]}};
    const json notes = call(mcp, "tune_get_notes", third);
    REQUIRE(notes["notes"].size() == 3);
    CHECK(notes["notes"][0]["pitch"].get<double>() == Approx(61.0).margin(1e-3));
    CHECK(notes["notes"][1]["pitch"].get<double>() == Approx(64.0).margin(1e-3));
    CHECK(notes["notes"][2]["pitch"].get<double>() == Approx(68.0).margin(1e-3));
    CHECK(notes["scale"]["key"] == "A");
    CHECK(notes["scale"]["type"] == "major");
    const core::TrackModel* low = bus.model().find_track(made["voices"][1]["track_id"].get<std::uint32_t>());
    REQUIRE(low != nullptr);
    CHECK(low->strip.gain_db == Approx(-6.0F));
    CHECK(low->clips.front().pitch_edit->notes[0].offset_cents == Approx(-1200.0F));
    CHECK(bus.model().find_clip(track, clip)->pitch_edit == nullptr);
    // A voice is an ordinary clip: editable like any other.
    json nudge = third;
    nudge.update({{"note_id", 1}, {"offset_cents", 500}});
    CHECK(call(mcp, "tune_set_note", nudge)["ok"].get<bool>());
    REQUIRE(call(mcp, "command_undo", json::object())["ok"].get<bool>());
    REQUIRE(call(mcp, "command_undo", json::object())["ok"].get<bool>());
    CHECK(bus.model().tracks.size() == 1 + core::make_empty_project().tracks.size());

    // With MIDI in the project its key is suggested and used, and the chords are reported.
    const auto keys = bus.create_track(core::TrackCategory::Instrument, "Keys");
    std::vector<core::MidiNote> chords;
    const int progression[4][3] = {{45, 49, 52}, {50, 54, 57}, {52, 56, 59}, {45, 49, 52}}; // A D E A
    for (int bar = 0; bar < 4; ++bar) {
        for (const int pitch : progression[bar]) {
            core::MidiNote n;
            n.pitch = static_cast<std::uint8_t>(pitch);
            n.start_beat = bar * 4.0;
            n.length_beats = 4.0;
            chords.push_back(n);
        }
    }
    REQUIRE(bus.create_midi_clip(keys, "chords", 0.0, 16.0, chords) != 0);
    const json suggested = call(mcp, "tune_suggest_harmony", ref);
    INFO(suggested.dump());
    CHECK(suggested["suggested"]["key"] == "A");
    CHECK(suggested["suggested"]["scale"] == "major");
    CHECK(suggested["suggested"]["source"] == "project");
    REQUIRE(suggested["chords"].size() == 2);
    CHECK(suggested["chords"][0]["symbol"] == "A");
    CHECK(suggested["chords"][1]["symbol"] == "D");
    const json grouped =
        call(mcp, "tune_create_harmony", with({{"preset", "third_and_fifth"}, {"group", true}, {"seed", 7}}));
    INFO(grouped.dump());
    REQUIRE(grouped["ok"].get<bool>());
    CHECK(grouped["key"]["source"] == "project");
    CHECK(grouped["chords_followed"] == 2);
    REQUIRE(grouped["voices"].size() == 2);
    REQUIRE(grouped.contains("group_track_id"));
    CHECK(bus.model().find_track(grouped["group_track_id"].get<std::uint32_t>())->kind ==
          core::TrackCategory::Group);
    REQUIRE(call(mcp, "command_undo", json::object())["ok"].get<bool>());
    CHECK(bus.model().find_track(grouped["group_track_id"].get<std::uint32_t>()) == nullptr);
    std::filesystem::remove_all(dir);
}

TEST_CASE("MCP Baccan Tune sends the corrected notes to a vocoder", "[mcp][tune][vocoder]") {
    const auto dir = std::filesystem::temp_directory_path() /
                     ("baccan_tune_mcp_vocoder_" + std::to_string(::getpid()));
    std::filesystem::remove_all(dir);
    baccan::audio::TuneService::Options options;
    options.cache_dir = dir;
    baccan::audio::TuneService service(options);
    baccan::audio::set_offline_tune_options(options);

    baccan::audio::AudioEngine engine;
    core::CommandBus bus(core::make_empty_project());
    bus.set_change_listener([&engine](const core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());
    baccan::ai::McpServer mcp(bus, engine);
    mcp.set_tune_service(&service);

    const auto track = bus.create_track(core::TrackCategory::Audio, "Voice");
    const auto after = bus.create_track(core::TrackCategory::Audio, "Other");
    const auto clip = bus.create_audio_clip(track, "take", 0.0, 8.0, "", melody()); // A3+30c C#4 E4
    const json ref{{"track_id", track}, {"clip_id", clip}};
    const auto with = [&](json extra) {
        extra.update(ref);
        return extra;
    };
    const auto refused = [&](const json& args) {
        const std::size_t undo = bus.undo_count();
        const json got = call(mcp, "tune_send_to_vocoder", args);
        INFO(got.dump());
        CHECK_FALSE(got["ok"].get<bool>());
        CHECK(bus.undo_count() == undo);
        return got["ok"].get<bool>() ? std::string() : got["error"]["code"].get<std::string>();
    };
    const auto pitches = [&](std::uint32_t t, std::uint32_t c) {
        std::vector<int> out;
        for (const core::MidiNote& n : bus.model().find_clip(t, c)->notes) {
            out.push_back(n.pitch);
        }
        return out;
    };

    const json listed = rpc(mcp, "tools/list", json::object());
    CHECK(listed.dump().find("\"tune_send_to_vocoder\"") != std::string::npos);
    CHECK(refused(ref) == "not_analysed");
    REQUIRE(call(mcp, "tune_analyze", ref)["ok"].get<bool>());
    REQUIRE(service.wait_idle(30s));
    CHECK(refused(with({{"octave", 3}})) == "bad_request");
    CHECK(refused(with({{"octave", 0.5}})) == "bad_request");
    CHECK(refused(with({{"mute_voice", "yes"}})) == "bad_request");
    CHECK(refused({{"track_id", track}, {"clip_id", 999}}) == "not_an_audio_clip");

    // The first note corrected from A3 + 30 cents to B3.
    REQUIRE(call(mcp, "tune_set_note", with({{"note_id", 1}, {"pitch", "B3"}}))["ok"].get<bool>());
    const std::size_t undo = bus.undo_count();
    const std::size_t tracks = bus.model().tracks.size();
    const json sent = call(mcp, "tune_send_to_vocoder", ref);
    INFO(sent.dump());
    REQUIRE(sent["ok"].get<bool>());
    CHECK(bus.undo_count() == undo + 1);
    const json& v = sent["vocoder"];
    CHECK(v["created"] == true);
    CHECK(v["notes"] == 3);
    CHECK(v["voice_muted"] == true);
    CHECK(v["track_name"] == "Voice (vocoder)");
    const auto vt = v["track_id"].get<std::uint32_t>();
    const auto vc = v["clip_id"].get<std::uint32_t>();
    const core::TrackModel* vocoder_track = bus.model().find_track(vt);
    REQUIRE(vocoder_track != nullptr);
    CHECK(vocoder_track->kind == core::TrackCategory::Instrument);
    CHECK_FALSE(vocoder_track->instrument.has_value());
    REQUIRE(vocoder_track->inserts[0].has_value());
    CHECK(vocoder_track->inserts[0]->plugin_id == "baccan.vocoder");
    CHECK(vocoder_track->inserts[0]->sidechain_track_id == track);
    CHECK(vocoder_track->inserts[0]->instance_id == v["instance_id"].get<std::uint32_t>());
    CHECK(bus.model().find_track(track)->strip.mute);
    CHECK(bus.model().tracks.size() == tracks + 1);
    // Placed right after the voice, before the next track.
    const auto& all = bus.model().tracks;
    const auto at = [&](std::uint32_t id) {
        return std::ranges::find_if(all, [id](const core::TrackModel& t) { return t.track_id == id; }) - all.begin();
    };
    CHECK(at(vt) == at(track) + 1);
    CHECK(at(after) == at(vt) + 1);
    // The notes as corrected, where they are sung (120 BPM: 2 beats a second).
    CHECK(pitches(vt, vc) == std::vector<int>{59, 61, 64});
    const core::ClipModel* notes_clip = bus.model().find_clip(vt, vc);
    CHECK(notes_clip->name == "take (notes)");
    CHECK(notes_clip->start_beat == Approx(0.0));
    CHECK(notes_clip->length_beats == Approx(8.0));
    CHECK(notes_clip->notes[0].start_beat == Approx(0.4).margin(0.1));
    CHECK(notes_clip->notes[1].start_beat == Approx(2.8).margin(0.1));
    CHECK(notes_clip->notes[2].start_beat == Approx(5.2).margin(0.1));
    CHECK(notes_clip->notes[2].length_beats == Approx(2.2).margin(0.15));

    // Corrected again and sent again: the same track, the new notes.
    REQUIRE(call(mcp, "tune_set_note", with({{"note_id", 2}, {"pitch", "D4"}}))["ok"].get<bool>());
    const json again = call(mcp, "tune_send_to_vocoder", with({{"octave", -1}, {"mute_voice", false}}));
    INFO(again.dump());
    REQUIRE(again["ok"].get<bool>());
    CHECK(again["vocoder"]["created"] == false);
    CHECK(again["vocoder"]["track_id"] == vt);
    CHECK(bus.model().tracks.size() == tracks + 1);
    CHECK(pitches(vt, vc) == std::vector<int>{47, 50, 52});
    REQUIRE(call(mcp, "command_undo", json::object())["ok"].get<bool>());
    CHECK(pitches(vt, vc) == std::vector<int>{59, 61, 64});

    // Undo takes the whole send back.
    REQUIRE(call(mcp, "command_undo", json::object())["ok"].get<bool>()); // the D4 edit
    REQUIRE(call(mcp, "command_undo", json::object())["ok"].get<bool>()); // the first send
    CHECK(bus.model().find_track(vt) == nullptr);
    CHECK_FALSE(bus.model().find_track(track)->strip.mute);
    std::filesystem::remove_all(dir);
}

TEST_CASE("MCP Baccan Tune: detection settings, unpitched blocks, add note, boundaries", "[mcp][tune][detection]") {
    const auto cache = std::filesystem::temp_directory_path() / "baccan_tune_mcp_detection_test";
    std::filesystem::remove_all(cache);
    baccan::audio::TuneService::Options options;
    options.cache_dir = cache;
    baccan::audio::TuneService service(options);
    baccan::audio::set_offline_tune_options(options);

    baccan::audio::AudioEngine engine;
    core::CommandBus bus(core::make_empty_project());
    bus.set_change_listener([&engine](const core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());
    baccan::ai::McpServer mcp(bus, engine);
    mcp.set_tune_service(&service);

    const baccan::tune::testing::Phrase phrase = baccan::tune::testing::make_phrase();
    auto buf = std::make_shared<core::AudioClipBuffer>();
    buf->sample_rate = static_cast<std::uint32_t>(phrase.sr);
    buf->samples_l = phrase.x;
    buf->samples_r = phrase.x;
    const auto track = bus.create_track(core::TrackCategory::Audio, "Voice");
    const auto clip = bus.create_audio_clip(track, "take", 0.0, 24.0, "", buf); // 12 s at 120 BPM
    const json ref{{"track_id", track}, {"clip_id", clip}};
    const auto with = [&](json extra) {
        extra.update(ref);
        return extra;
    };
    const auto edit = [&] { return bus.model().find_clip(track, clip)->pitch_edit; };

    REQUIRE(call(mcp, "tune_analyze", ref)["ok"].get<bool>());
    REQUIRE(service.wait_idle(60s));
    const json first = call(mcp, "tune_get_notes", ref);
    REQUIRE(first["ok"].get<bool>());
    CHECK(first["detection"]["preset"] == "normal");
    const std::size_t normal_notes = first["notes"].size();

    // The 50 ms syllable (0.30 s) is an unpitched block, found but not stored.
    const json listed = call(mcp, "tune_unpitched", ref);
    REQUIRE(listed["ok"].get<bool>());
    json word;
    for (const json& b : listed["unpitched"]) {
        if (b["start_s"].get<double>() < 0.33 && b["end_s"].get<double>() > 0.32) {
            word = b;
        }
    }
    REQUIRE(word.is_object());
    CHECK(word["block_id"] == 0);
    CHECK(word["stored"] == false);

    // Move it 20 ms earlier: one undo step, the clip is not split, the notes are untouched.
    const std::size_t undo_before = bus.undo_count();
    const json moved = call(mcp, "tune_edit_unpitched", with({{"at_s", 0.32}, {"move_s", -0.02}}));
    INFO(moved.dump());
    REQUIRE(moved["ok"].get<bool>());
    CHECK(bus.undo_count() == undo_before + 1);
    CHECK(bus.model().find_track(track)->clips.size() == 1);
    REQUIRE(edit() != nullptr);
    std::uint32_t block_id = 0;
    for (const auto& n : edit()->notes) {
        if (n.unpitched) {
            block_id = n.id;
            CHECK(n.start_s == Approx(word["start_s"].get<double>() - 0.02));
        }
    }
    REQUIRE(block_id != 0);
    const json after = call(mcp, "tune_get_notes", ref);
    std::size_t pitched = 0;
    for (const json& n : after["notes"]) {
        pitched += n.value("unpitched", false) ? 0 : 1;
    }
    CHECK(pitched == normal_notes);

    // No pitch on a block, unless converted.
    const json refused = call(mcp, "tune_set_note", with({{"note_id", block_id}, {"offset_cents", 100}}));
    CHECK(refused["error"]["code"] == "unpitched");
    CHECK(call(mcp, "tune_edit_unpitched", with({{"block_id", block_id}, {"pitch", "A2"}}))["error"]["code"] ==
          "unpitched");
    const json level = call(mcp, "tune_edit_unpitched", with({{"block_id", block_id}, {"gain_db", -6}}));
    REQUIRE(level["ok"].get<bool>());
    CHECK(edit()->find(block_id)->gain_db == -6.0F);

    // "Add note" over the breath: no reliable pitch, so a block, and it says so.
    const json breath = call(mcp, "tune_add_note", with({{"start_s", 10.33}, {"end_s", 10.57}, {"pitch", "C3"}}));
    REQUIRE(breath["ok"].get<bool>());
    CHECK(breath["pitched"] == false);
    CHECK_FALSE(breath["message"].get<std::string>().empty());

    // A note's start moves earlier without moving audio: the "s" before the vowel at 8.2 s.
    std::uint32_t s_note = 0;
    double s_start = 0.0;
    for (const auto& n : edit()->notes) {
        if (!n.unpitched && n.source_start_s > 8.1 && n.source_start_s < 8.3) {
            s_note = n.id;
            s_start = n.source_start_s;
        }
    }
    REQUIRE(s_note != 0);
    const json boundary = call(mcp, "tune_set_boundary", with({{"note_id", s_note}, {"edge", "start"}, {"at_s", 8.13}}));
    INFO(boundary.dump());
    REQUIRE(boundary["ok"].get<bool>());
    CHECK(edit()->find(s_note)->start_s == Approx(8.13));
    CHECK(edit()->find(s_note)->source_start_s == Approx(8.13));
    CHECK(edit()->find(s_note)->source_start_s < s_start);

    // Sensitive detection: analysed in the background, applied by the second call, edits kept.
    const json changed = call(mcp, "tune_set_note", with({{"note_id", s_note}, {"offset_cents", 200}}));
    REQUIRE(changed["ok"].get<bool>());
    const json pending = call(mcp, "tune_analyze", with({{"sensitivity", "sensitive"}}));
    REQUIRE(pending["ok"].get<bool>());
    CHECK(pending["applied"] == false);
    REQUIRE(service.wait_idle(60s));
    const std::size_t before_apply = bus.undo_count();
    const json applied = call(mcp, "tune_analyze", with({{"sensitivity", "sensitive"}}));
    INFO(applied.dump());
    REQUIRE(applied["ok"].get<bool>());
    CHECK(applied["applied"] == true);
    CHECK(bus.undo_count() == before_apply + 1);
    CHECK(edit()->detection == baccan::tune::detection_preset(baccan::tune::DetectionPreset::Sensitive));
    CHECK(applied["note_count"].get<std::size_t>() > normal_notes);
    CHECK(call(mcp, "tune_get_notes", ref)["detection"]["preset"] == "sensitive");
    bool offset_kept = false;
    for (const auto& n : edit()->notes) {
        const double target = n.detected_midi + n.offset_cents / 100.0; // the pitch it was moved to: A2 + 2
        offset_kept = offset_kept || (n.offset_cents != 0.0F && n.source_start_s > 8.0 && n.source_start_s < 8.3 &&
                                      std::fabs(target - 47.0) < 0.3);
    }
    CHECK(offset_kept);
    CHECK(call(mcp, "tune_analyze", with({{"sensitivity", "loud"}}))["error"]["code"] == "bad_request");
    CHECK(call(mcp, "tune_analyze", with({{"detection", {{"volume", 3}}}}))["error"]["code"] == "bad_request");
    REQUIRE(bus.undo());
    CHECK(edit()->detection.is_default());
    std::filesystem::remove_all(cache);
}
