// Baccan Sampler end to end (docs/SAMPLER.md): the MCP tools, recording from the inputs and the
// Master, resampling, Send to Sampler, and the engine playing the zones. Everything renders offline.

#include "pad_sample_test_utils.hpp"

#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "audio/recording_session.hpp"
#include "audio/devices/device.hpp"
#include "audio/rt_alloc_guard.hpp"
#include "audio/sampler_service.hpp"
#include "audio/track_render.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"
#include "core/sampler_zones.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <numbers>
#include <string>
#include <thread>
#include <vector>

using nlohmann::json;
using namespace baccan;
using baccan::test::TempDir;
using Catch::Approx;

namespace {

constexpr std::uint32_t kBlock = 256;

core::AudioClipBuffer tone(double hz, std::size_t frames, float amplitude = 0.5F) {
    core::AudioClipBuffer b;
    b.sample_rate = 48000;
    b.samples_l.resize(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        b.samples_l[i] = static_cast<float>(amplitude * std::sin(2.0 * std::numbers::pi * hz * i / 48000.0));
    }
    b.samples_r = b.samples_l;
    return b;
}

struct Studio {
    TempDir dir;
    audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    ai::McpServer mcp{bus, engine};

    explicit Studio(const std::string& tag) : dir(tag) {
        engine.graph().prepare(48000.0, kBlock);
        bus.set_change_listener([this](const core::ProjectModel& p) { engine.sync_from_project(p); });
        engine.sync_from_project(bus.model());
        mcp.set_recording_context(nullptr, [this] { return dir.path / "rec"; });
    }

    json rpc(const std::string& method, const json& params) {
        const json req{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}};
        return json::parse(mcp.handle_jsonrpc_message(req.dump()));
    }
    json call(const std::string& tool, const json& args) {
        return rpc("tools/call", {{"name", tool}, {"arguments", args}})["result"]["structuredContent"];
    }
    json zones(std::size_t sampler = 0) {
        const auto r = rpc("resources/read", {{"uri", "baccan://sampler/zones"}});
        return json::parse(r["result"]["contents"][0]["text"].get<std::string>())["samplers"][sampler]["zones"];
    }
    std::filesystem::path wav(const std::string& name, const core::AudioClipBuffer& b) {
        return baccan::test::write_float_wav(dir.path / name, b);
    }

    /// Processes blocks with the inputs at the constant `input`, returning the left output.
    std::vector<float> run(int blocks, float input = 0.0F) {
        std::vector<float> out(static_cast<std::size_t>(blocks) * kBlock);
        std::array<float, kBlock> right{};
        std::array<float, kBlock> in{};
        in.fill(input);
        const std::array<const float*, 2> inputs{in.data(), in.data()};
        audio::reset_rt_alloc_violations();
        for (int b = 0; b < blocks; ++b) {
            engine.process_block_inputs(out.data() + static_cast<std::size_t>(b) * kBlock, right.data(), kBlock,
                                        inputs.data(), 2U);
            if (b % 64 == 63) { // let the collector thread keep up
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }
        CHECK(audio::rt_alloc_violations() == 0);
        return out;
    }
    void note(std::uint32_t track, int key, bool on) {
        engine.submit_command(on ? audio::EngineCommand::make_note_on(track, static_cast<std::uint8_t>(key), 1.0F)
                                 : audio::EngineCommand::make_note_off(track, static_cast<std::uint8_t>(key)));
    }
};

float peak(const std::vector<float>& v, std::size_t from = 0) {
    float p = 0.0F;
    for (std::size_t i = from; i < v.size(); ++i) {
        p = std::max(p, std::fabs(v[i]));
    }
    return p;
}

} // namespace

TEST_CASE("MCP sampler: load, list, edit zones, clear, undo, and hear it through the engine", "[mcp][sampler]") {
    Studio s("mcp-sampler");
    const auto wav = s.wav("note.wav", tone(261.63, 24000));

    const auto tools = s.rpc("tools/list", json::object()).dump();
    for (const char* name : {"sampler_load", "sampler_add_samples", "sampler_set_zone", "sampler_clear_zone",
                             "sampler_slice", "sampler_send_clip", "sampler_record", "sampler_resample",
                             "sampler_open_editor"}) {
        CHECK(tools.find(name) != std::string::npos);
    }
    CHECK(s.rpc("resources/list", json::object()).dump().find("baccan://sampler/zones") != std::string::npos);

    const std::size_t steps = s.bus.undo_count();
    const auto loaded = s.call("sampler_load", {{"audio_path", wav.string()}});
    REQUIRE(loaded["ok"] == true);
    const std::uint32_t track = loaded["track_id"].get<std::uint32_t>();
    CHECK(s.bus.undo_count() == steps + 1);
    CHECK(loaded["detected_root"]["note"] == "C4");
    auto zones = s.zones();
    REQUIRE(zones.size() == 1U);
    CHECK(zones[0]["key_low"] == 0);
    CHECK(zones[0]["key_high"] == 127);
    CHECK(zones[0]["root_key"] == 60);
    CHECK(std::fabs(zones[0]["tune_cents"].get<double>()) < 6.0);
    CHECK(zones[0]["frames"] == 24000);

    s.run(1);
    s.note(track, 60, true);
    CHECK(peak(s.run(20)) > 0.1F); // the engine plays the zone
    s.note(track, 60, false);
    s.run(40);
    CHECK(peak(s.run(4)) < 1e-4F);

    const auto edited = s.call("sampler_set_zone",
                               {{"track_id", track}, {"zone_id", 0}, {"root_key", "D4"}, {"gain_db", -6},
                                {"loop", "forward"}, {"loop_start_seconds", 0.1}, {"loop_end", 20000},
                                {"crossfade_ms", 5}, {"one_shot", false}, {"key_high", 72}});
    REQUIRE(edited["ok"] == true);
    CHECK(edited["zone"]["root_key"] == 62);
    CHECK(edited["zone"]["loop"] == "forward");
    CHECK(edited["zone"]["loop_start"] == 4800);
    CHECK(edited["zone"]["loop_end"] == 20000);
    CHECK(edited["zone"]["key_high"] == 72);
    CHECK(s.bus.undo_count() == steps + 2);
    CHECK(s.call("sampler_set_zone", {{"track_id", track}, {"zone_id", 0}, {"gain_db", -6}})["changed"] == false);
    CHECK(s.bus.undo_count() == steps + 2);

    // Bad requests change nothing and say why.
    for (const json& bad : {json{{"track_id", track}, {"zone_id", 3}}, json{{"track_id", track}},
                            json{{"track_id", track}, {"zone_id", 0}, {"root_key", 400}},
                            json{{"track_id", track}, {"zone_id", 0}, {"loop", "pingpong"}},
                            json{{"track_id", track}, {"zone_id", 0}, {"start", 30000}},
                            json{{"track_id", track}, {"zone_id", 0}, {"start", 500}, {"end", 100}},
                            json{{"track_id", track}, {"zone_id", 0}, {"gain_db", "loud"}},
                            json{{"track_id", track}, {"audio_path", "/nonexistent.wav"}},
                            json{{"track_id", 999}, {"zone_id", 0}}}) {
        CAPTURE(bad.dump());
        const auto r = s.call("sampler_set_zone", bad);
        CHECK(r["ok"] == false);
        CHECK(r["error"].is_string());
    }
    CHECK(s.bus.undo_count() == steps + 2);

    const auto second = s.call("sampler_set_zone",
                               {{"track_id", track}, {"audio_path", s.wav("hi.wav", tone(880, 4800)).string()},
                                {"key_low", 73}});
    REQUIRE(second["ok"] == true);
    CHECK(second["zone_id"] == 1);
    CHECK(second["zone"]["root_note"] == "A5");

    CHECK(s.call("sampler_clear_zone", {{"track_id", track}})["ok"] == false);
    CHECK(s.call("sampler_clear_zone", {{"track_id", track}, {"zone_id", 1}})["ok"] == true);
    CHECK(s.zones().size() == 1U);
    CHECK(s.call("sampler_clear_zone", {{"track_id", track}, {"all", true}})["ok"] == true);
    CHECK(s.zones().empty());
    REQUIRE(s.bus.undo());
    REQUIRE(s.bus.undo());
    CHECK(s.zones().size() == 2U);
    CHECK(s.call("sampler_open_editor", {{"track_id", track}})["ok"] == false); // no window here

    // The sound parameters and presets are the ordinary plugin tools (invariant 7).
    const auto preset = s.call("plugin_load_preset", {{"track_id", track}, {"slot_role", "instrument"},
                                                      {"preset_name", "Pluck"}});
    CHECK(preset["ok"] == true);
    const auto param = s.call("plugin_set_param", {{"track_id", track}, {"slot_role", "instrument"},
                                                   {"param_name", "filter_type"}, {"normalized_value", 0.4}});
    CHECK(param["ok"] == true);
    CHECK(param["display"] == "Low Pass 24");
    const auto routed = s.call("plugin_set_param", {{"track_id", track}, {"slot_role", "instrument"},
                                                    {"param_name", "mod_1_target"}, {"normalized_value", 2.0 / 9.0}});
    CHECK(routed["display"] == "Cutoff");
    const auto catalog = s.rpc("resources/read", {{"uri", "baccan://plugins/catalog"}}).dump();
    CHECK(catalog.find("baccan.sampler") != std::string::npos);
    CHECK(catalog.find("Mono Bass") != std::string::npos);
}

TEST_CASE("MCP sampler: multisample and slices", "[mcp][sampler]") {
    Studio s("mcp-slices");
    const auto low = s.wav("low.wav", tone(130.81, 24000));
    const auto high = s.wav("high.wav", tone(523.25, 24000));
    const auto added = s.call("sampler_add_samples", {{"audio_paths", {high.string(), low.string()}}});
    REQUIRE(added["ok"] == true);
    const std::uint32_t track = added["track_id"].get<std::uint32_t>();
    auto zones = s.zones();
    REQUIRE(zones.size() == 2U);
    CHECK(zones[0]["root_note"] == "C5");
    CHECK(zones[0]["key_low"] == 61);
    CHECK(zones[1]["key_high"] == 60);

    REQUIRE(s.call("sampler_load", {{"track_id", track}, {"audio_path", low.string()}})["ok"] == true);
    const std::size_t steps = s.bus.undo_count();
    const auto sliced = s.call("sampler_slice", {{"track_id", track}, {"method", "equal"}, {"count", 4},
                                                 {"write_midi", true}, {"at_beat", 4}, {"source_bpm", 120}});
    REQUIRE(sliced["ok"] == true);
    CHECK(sliced["zone_ids"].size() == 4U);
    CHECK(sliced["sampler"]["layout"] == "slices");
    CHECK(s.bus.undo_count() == steps + 1);
    zones = s.zones();
    CHECK(zones[2]["key_low"] == 38);
    CHECK(zones[2]["start"] == 12000);
    const core::TrackModel& t = *s.bus.model().find_track(track);
    REQUIRE(t.clips.size() == 1U);
    CHECK(t.clips[0].clip_id == sliced["clip_id"].get<std::uint32_t>());
    CHECK(t.clips[0].start_beat == 4.0);
    CHECK(t.clips[0].length_beats == 1.0); // half a second at 120 BPM

    // Slicing again cuts the same span.
    const auto again = s.call("sampler_slice", {{"track_id", track}, {"method", "equal"}, {"count", 6},
                                                {"base_key", "C3"}});
    REQUIRE(again["ok"] == true);
    zones = s.zones();
    REQUIRE(zones.size() == 6U);
    CHECK(zones[0]["key_low"] == 48);
    CHECK(zones[5]["end"] == 24000);
    CHECK(s.call("sampler_slice", {{"track_id", track}, {"method", "magic"}})["ok"] == false);
    CHECK(s.call("sampler_slice", {{"track_id", track}, {"method", "transients"}})["ok"] == false); // a steady tone
}

TEST_CASE("Sampler recording captures the inputs or the live Master and loads the take", "[audio][sampler][record]") {
    Studio s("mcp-record");
    s.run(1);
    const auto status = s.call("sampler_record", {{"action", "status"}});
    CHECK(status["recording"] == false);
    CHECK(s.call("sampler_record", {{"action", "stop"}})["ok"] == false);

    REQUIRE(s.call("sampler_record", {{"action", "start"}, {"source", "input"}})["recording"] == true);
    CHECK(s.call("sampler_record", {{"action", "start"}})["ok"] == false); // already running
    s.run(20, 0.0F);
    s.run(40, 0.25F);
    s.run(20, 0.0F);
    const std::size_t steps = s.bus.undo_count();
    const auto take = s.call("sampler_record", {{"action", "stop"}, {"detect_root", false}});
    REQUIRE(take["ok"] == true);
    CHECK(s.bus.undo_count() == steps + 1);
    const std::uint32_t first = take["track_id"].get<std::uint32_t>();
    auto zone = s.zones()[0];
    CHECK(std::filesystem::exists(zone["audio_path"].get<std::string>()));
    CHECK(zone["audio_path"].get<std::string>().find("Sampler") != std::string::npos);
    CHECK(zone["frames"] == 80 * kBlock); // the file keeps everything...
    CHECK(zone["start"] == 20 * kBlock - 48); // ...the zone starts at the sound
    CHECK(zone["end"] == 60 * kBlock + 480);

    // A silent take does not replace the sample.
    REQUIRE(s.call("sampler_record", {{"action", "start"}})["ok"] == true);
    s.run(10, 0.0F);
    const auto silent = s.call("sampler_record", {{"action", "stop"}, {"track_id", first}});
    CHECK(silent["ok"] == false);
    CHECK(s.zones()[0]["audio_path"] == zone["audio_path"]);
    CHECK(s.call("sampler_record", {{"action", "status"}})["recording"] == false);

    // The Master: play the sampler and record what comes out, into a second sampler.
    REQUIRE(s.call("sampler_record", {{"action", "start"}, {"source", "master"}})["ok"] == true);
    s.note(first, 60, true);
    s.run(30, 0.9F); // the inputs are not part of the Master
    s.note(first, 60, false);
    s.run(10);
    const auto master = s.call("sampler_record", {{"action", "stop"}, {"detect_root", false}});
    REQUIRE(master["ok"] == true);
    const auto recorded = s.zones(1)[0];
    CHECK(recorded["end"].get<int>() - recorded["start"].get<int>() > 20 * static_cast<int>(kBlock));
    const auto buffer = s.bus.model()
                            .find_track(master["track_id"].get<std::uint32_t>())
                            ->instrument->samples[0]
                            .buffer;
    const float loudest = peak(buffer->samples_l);
    CHECK(loudest > 0.05F);
    CHECK(loudest < 0.5F);

    REQUIRE(s.call("sampler_record", {{"action", "start"}})["ok"] == true);
    CHECK(s.call("sampler_record", {{"action", "cancel"}})["recording"] == false);
}

TEST_CASE("Resample and Send to Sampler render what the project plays", "[audio][sampler][resample]") {
    Studio s("mcp-resample");
    const auto wav = s.wav("clip.wav", tone(440.0, 48000, 0.4F));
    const std::uint32_t audio = s.bus.create_track(core::TrackCategory::Audio, "Take");
    REQUIRE(s.call("clip_create_audio", {{"track_id", audio}, {"audio_path", wav.string()}, {"start_beat", 0}})
                ["ok"] == true);
    REQUIRE(s.bus.model().find_track(audio)->clips.size() == 1U);
    const std::uint32_t clip = s.bus.model().find_track(audio)->clips[0].clip_id;
    REQUIRE(s.bus.set_clip_audio_params(audio, clip, -6.0F, 0.0, 0.0));

    const auto sent = s.call("sampler_send_clip", {{"track_id", audio}, {"clip_id", clip}});
    REQUIRE(sent["ok"] == true);
    const std::uint32_t sampler = sent["track_id"].get<std::uint32_t>();
    CHECK(sent["detected_root"]["note"] == "A4");
    auto buffer = s.bus.model().find_track(sampler)->instrument->samples[0].buffer;
    CHECK(peak(buffer->samples_l) == Approx(0.4F * std::pow(10.0F, -0.3F)).epsilon(0.01)); // with the clip gain

    const std::size_t steps = s.bus.undo_count();
    const auto resampled = s.call("sampler_resample", {{"source_track_id", audio}, {"start_beat", 0},
                                                       {"end_beat", 1}});
    REQUIRE(resampled["ok"] == true);
    CHECK(s.bus.undo_count() == steps + 1);
    buffer = s.bus.model().find_track(resampled["track_id"].get<std::uint32_t>())->instrument->samples[0].buffer;
    CHECK(buffer->frame_count() == 24000U); // one beat at 120 BPM
    CHECK(peak(buffer->samples_l) > 0.1F);

    CHECK(s.call("sampler_resample", {{"source_track_id", sampler}, {"start_beat", 0}, {"end_beat", 1},
                                      {"target_track_id", sampler}})["ok"] == false);
    CHECK(s.call("sampler_resample", {{"start_beat", 100}, {"end_beat", 104}})["ok"] == false); // silent
    CHECK(s.call("sampler_resample", {{"start_beat", 2}, {"end_beat", 1}})["ok"] == false);
    CHECK(s.call("sampler_send_clip", {{"track_id", audio}, {"clip_id", 999}})["ok"] == false);
}

TEST_CASE("Live zone edits reach the engine without cutting held notes or allocating", "[audio][sampler][rt]") {
    Studio s("mcp-live");
    const auto wav = s.wav("long.wav", tone(220.0, 96000));
    const auto loaded = s.call("sampler_load", {{"audio_path", wav.string()}, {"detect_root", false}});
    const std::uint32_t track = loaded["track_id"].get<std::uint32_t>();
    s.run(1);
    s.note(track, 60, true);
    s.run(8);
    for (int i = 0; i < 20; ++i) {
        REQUIRE(s.call("sampler_set_zone", {{"track_id", track}, {"zone_id", 0}, {"gain_db", -i * 0.5}})["ok"] == true);
        CHECK(peak(s.run(2)) > 0.05F);
    }
    // Replacing the sample fades the old note out; the next note plays the new one.
    REQUIRE(s.call("sampler_load", {{"track_id", track}, {"audio_path", s.wav("new.wav", tone(880, 4800)).string()}})["ok"] ==
            true);
    s.run(4);
    CHECK(peak(s.run(4)) < 1e-4F);
    s.note(track, 60, true);
    CHECK(peak(s.run(4)) > 0.1F);
    // Undo restores the earlier sample in the engine too.
    REQUIRE(s.bus.undo());
    s.run(4);
    s.note(track, 60, true);
    s.run(40);
    CHECK(peak(s.run(8)) > 0.05F); // the long sample is still sounding
}

TEST_CASE("A sampler track renders offline from its first block, as it plays live", "[audio][sampler][render]") {
    Studio s("mcp-offline");
    const auto loaded = s.call("sampler_load", {{"audio_path", s.wav("tone.wav", tone(220, 96000)).string()},
                                                {"detect_root", false}});
    const std::uint32_t track = loaded["track_id"].get<std::uint32_t>();
    core::MidiNote note;
    note.pitch = 60;
    note.velocity = 127;
    note.start_beat = 0.0;
    note.length_beats = 1.0;
    REQUIRE(s.bus.create_midi_clip(track, "line", 0.0, 2.0, {note}) != 0U);

    const auto offline = audio::capture_tracks(s.bus.model(), {track}, audio::TapPoint::PreFader, 0.0, 1.0, 48000);
    REQUIRE(offline.size() == 1U);
    const core::AudioClipBuffer& rendered = *offline.front().buffer;
    REQUIRE(rendered.frame_count() == 24000U);
    // The very first frames carry the sample: a fresh device has its zones before its first block.
    CHECK(peak(std::vector<float>(rendered.samples_l.begin(), rendered.samples_l.begin() + 256)) > 0.2F);

    s.run(1);
    s.engine.submit_command(audio::EngineCommand::make_play(true));
    const std::vector<float> live = s.run(40);
    const float master = peak(live);
    CHECK(master > 0.2F);
    const auto mix = audio::capture_tracks(s.bus.model(), {0}, audio::TapPoint::PostFader, 0.0, 1.0, 48000);
    REQUIRE(mix.size() == 1U);
    for (std::size_t i = 0; i < live.size(); i += 97) {
        REQUIRE(live[i] == Approx(mix.front().buffer->samples_l[i]).margin(1e-5));
    }

    // Bounce and freeze take the same road.
    REQUIRE(audio::bounce_track(s.bus, track, s.dir.path / "bounce", 48000) != 0U);
    const core::TrackModel& bounced = s.bus.model().tracks.back().kind == core::TrackCategory::Audio
                                          ? s.bus.model().tracks.back()
                                          : s.bus.model().tracks[s.bus.model().tracks.size() - 2];
    bool found = false;
    for (const core::TrackModel& t : s.bus.model().tracks) {
        for (const core::ClipModel& c : t.clips) {
            if (c.kind == core::ClipKind::Audio && c.audio_buffer != nullptr) {
                found = true;
                CHECK(peak(c.audio_buffer->samples_l) > 0.2F);
            }
        }
    }
    (void)bounced;
    CHECK(found);
}

TEST_CASE("The transport recording and the sampler recording do not take each other's takes",
          "[audio][sampler][record]") {
    Studio s("mcp-two-recorders");
    audio::RecordingSession session;
    const std::uint32_t armed = s.bus.create_track(core::TrackCategory::Audio, "Mic");
    REQUIRE(s.bus.set_track_armed(armed, true));
    s.run(1);
    audio::sampler::Recorder recorder(s.engine);
    REQUIRE(recorder.start(audio::sampler::RecordSource::Input, 0, false));
    // The transport cannot start over it, and stopping the transport's (idle) session leaves it alone.
    CHECK(audio::start_recording(s.engine, s.bus, session, {}) == 0U);
    s.run(8, 0.5F);
    CHECK(audio::stop_recording_and_commit(s.engine, s.bus, session, s.dir.path / "takes") == 0U);
    CHECK(s.engine.is_capturing_audio());
    const auto take = recorder.stop(s.bus, 0, s.dir.path / "rec", false, false);
    REQUIRE(take.ok);
    CHECK(s.bus.model().find_track(armed)->clips.empty());

    // And the other way round.
    REQUIRE(audio::start_recording(s.engine, s.bus, session, {}) == 1U);
    std::string error;
    CHECK_FALSE(recorder.start(audio::sampler::RecordSource::Master, 0, true, &error));
    CHECK_FALSE(error.empty());
    s.run(8, 0.5F);
    CHECK(audio::stop_recording_and_commit(s.engine, s.bus, session, s.dir.path / "takes") == 1U);
}

TEST_CASE("MCP sampler: credits are set, listed and follow recordings and resamples", "[mcp][sampler][credits]") {
    Studio s("mcp-credits");
    const auto loaded = s.call("sampler_load", {{"audio_path", s.wav("oud.wav", tone(220, 48000)).string()},
                                                {"author", "Ada Example"}, {"source", "https://example.org/oud"},
                                                {"licence", "CC0 1.0"}});
    REQUIRE(loaded["ok"] == true);
    const std::uint32_t track = loaded["track_id"].get<std::uint32_t>();
    CHECK(s.zones()[0]["credit"]["author"] == "Ada Example");
    CHECK(loaded["sampler"]["credits"][0]["licence"] == "CC0 1.0");
    const auto more = s.call("sampler_add_samples", {{"track_id", track},
                                                    {"audio_paths", {s.wav("more.wav", tone(440, 4800)).string()}},
                                                    {"author", "Cy Third"}});
    REQUIRE(more["ok"] == true);
    CHECK(s.zones()[0]["credit"]["author"] == "Ada Example"); // adding keeps what was there
    CHECK(s.zones()[1]["credit"]["author"] == "Cy Third");
    REQUIRE(s.bus.undo());
    const auto edited = s.call("sampler_set_zone", {{"track_id", track}, {"zone_id", 0}, {"author", "Ada E."}});
    REQUIRE(edited["ok"] == true);
    CHECK(edited["zone"]["credit"]["author"] == "Ada E.");
    CHECK(edited["zone"]["credit"]["licence"] == "CC0 1.0");
    CHECK(s.call("sampler_set_zone", {{"track_id", track}, {"zone_id", 0}, {"author", 7}})["ok"] == false);

    core::MidiNote note;
    note.pitch = 60;
    note.length_beats = 1.0;
    REQUIRE(s.bus.create_midi_clip(track, "line", 0.0, 1.0, {note}) != 0U);
    const auto resampled = s.call("sampler_resample", {{"source_track_id", track}, {"start_beat", 0}, {"end_beat", 1}});
    REQUIRE(resampled["ok"] == true);
    const auto credit = resampled["sampler"]["credits"][0];
    CHECK(credit["author"] == "Ada E.");
    CHECK(credit["licence"] == "CC0 1.0");
    CHECK(credit["source"].get<std::string>().find("Resampled in Baccan Studio") != std::string::npos);
    CHECK(credit["source"].get<std::string>().find("example.org/oud") != std::string::npos);

    s.run(1);
    REQUIRE(s.call("sampler_record", {{"action", "start"}})["ok"] == true);
    s.run(20, 0.3F);
    const auto take = s.call("sampler_record", {{"action", "stop"}, {"detect_root", false}});
    CHECK(take["sampler"]["credits"][0]["source"] == "Recorded in Baccan Studio (input 1)");

    const std::uint32_t drums = s.bus.create_track(core::TrackCategory::Instrument, "Drums", 0, "baccan.drums");
    const auto pad = s.call("drums_set_pad_sample", {{"track_id", drums}, {"pad", 0},
                                                     {"audio_path", s.wav("kick.wav", tone(60, 4800)).string()},
                                                     {"author", "Bo Other"}, {"licence", "CC0 1.0"}});
    REQUIRE(pad["ok"] == true);
    CHECK(pad["pad"]["sample"]["credit"]["author"] == "Bo Other");
}

TEST_CASE("MCP sampler: library files bring their credits through load, add, pads and Send to Sampler",
          "[mcp][sampler][credits]") {
    Studio s("mcp-library-credits");
    const auto source = s.wav("oud.wav", tone(220, 48000));
    const auto library = source.parent_path() / "Libraries" / "Oud Library";
    std::filesystem::create_directories(library);
    const auto file = library / "oud.wav";
    std::filesystem::copy_file(source, file);
    std::ofstream(library.parent_path() / "CREDITS.json")
        << R"({"libraries": [{"folder": "Oud Library", "authors": ["Ada Example"], "licence": "CC0-1.0",
                             "url": "https://example.org/oud"}]})";

    const auto loaded = s.call("sampler_load", {{"audio_path", file.string()}});
    REQUIRE(loaded["ok"] == true);
    const std::uint32_t track = loaded["track_id"].get<std::uint32_t>();
    CHECK(s.zones()[0]["credit"]["author"] == "Ada Example");
    CHECK(s.zones()[0]["credit"]["licence"] == "CC0-1.0");
    const auto added = s.call("sampler_add_samples",
                              {{"track_id", track}, {"audio_paths", {file.string()}}, {"author", "Cy Third"}});
    REQUIRE(added["ok"] == true);
    CHECK(s.zones()[1]["credit"]["author"] == "Cy Third");
    CHECK(s.zones()[1]["credit"]["source"] == "https://example.org/oud"); // the rest is still the library's

    const std::uint32_t drums = s.bus.create_track(core::TrackCategory::Instrument, "Drums", 0, "baccan.drums");
    const auto pad = s.call("drums_set_pad_sample", {{"track_id", drums}, {"pad", 0}, {"audio_path", file.string()}});
    REQUIRE(pad["ok"] == true);
    CHECK(pad["pad"]["sample"]["credit"]["author"] == "Ada Example");

    // An audio clip of a library file keeps the credit when it is sent to a sampler.
    const std::uint32_t audio = s.bus.create_track(core::TrackCategory::Audio, "Take", 0);
    auto buffer = std::make_shared<core::AudioClipBuffer>(tone(220, 48000));
    const std::uint32_t clip = s.bus.create_audio_clip(audio, "oud", 0.0, 2.0, file.string(), buffer);
    REQUIRE(clip != 0U);
    const auto sent = s.call("sampler_send_clip", {{"track_id", audio}, {"clip_id", clip}});
    REQUIRE(sent["ok"] == true);
    CHECK(sent["sampler"]["credits"][0]["author"] == "Ada Example");
}

TEST_CASE("MCP sampler: a single-cycle waveform loads looped and in tune", "[mcp][sampler][smpl]") {
    Studio s("mcp-cycle");
    core::AudioClipBuffer cycle = tone(48000.0 / 480.0, 480);
    const auto wav = s.wav("cycle.wav", cycle);
    { // a forward loop over the whole file, unity note 60
        std::string chunk(36 + 24, '\0');
        const auto put = [&chunk](std::size_t at, std::uint32_t v) {
            for (int i = 0; i < 4; ++i) {
                chunk[at + static_cast<std::size_t>(i)] = static_cast<char>((v >> (8 * i)) & 0xFFU);
            }
        };
        put(12, 60);
        put(28, 1);
        put(36 + 12, 479);
        std::ofstream out(wav, std::ios::binary | std::ios::app);
        const std::uint32_t size = 60;
        out.write("smpl", 4);
        out.write(reinterpret_cast<const char*>(&size), 4);
        out.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
    }
    const auto loaded = s.call("sampler_load", {{"audio_path", wav.string()}});
    REQUIRE(loaded["ok"] == true);
    const std::uint32_t track = loaded["track_id"].get<std::uint32_t>();
    const auto zone = s.zones()[0];
    CHECK(zone["loop"] == "forward");
    CHECK(zone["root_note"] == "G2"); // 100 Hz
    s.run(1);
    s.note(track, 60, true);
    s.run(40);
    const std::vector<float> out = s.run(40);
    int crossings = 0;
    for (std::size_t i = 1; i < out.size(); ++i) {
        crossings += out[i - 1] < 0.0F && out[i] >= 0.0F ? 1 : 0;
    }
    const double hz = crossings * 48000.0 / static_cast<double>(out.size());
    CHECK(hz == Approx(261.63).epsilon(0.01)); // it keeps sounding, at the note played
}
