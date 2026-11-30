// M26: channel pressure (aftertouch): hardware message, instrument response, controller lane
// playback, MIDI file and project round trips.
#include "audio/audio_engine.hpp"
#include "audio/audio_graph.hpp"
#include "audio/devices/basic_synth.hpp"
#include "audio/engine_command.hpp"
#include "audio/recording_session.hpp"
#include "core/command_bus.hpp"
#include "core/midi_file.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <filesystem>
#include <vector>

using namespace baccan;
using Catch::Approx;

TEST_CASE("Aftertouch: a two-byte channel pressure message becomes an engine command", "[m26][midi][aftertouch]") {
    audio::EngineCommand cmd;
    const std::uint8_t full[2] = {0xD3, 127};
    REQUIRE(audio::AudioEngine::midi_message_to_command(full, 2, 5, cmd));
    CHECK(cmd.type == audio::EngineCommandType::ChannelPressure);
    CHECK(cmd.track_id == 5);
    CHECK(cmd.u8_b == 3);
    CHECK(cmd.float_a == Approx(1.0F));
    const std::uint8_t half[2] = {0xD0, 64};
    REQUIRE(audio::AudioEngine::midi_message_to_command(half, 2, 5, cmd));
    CHECK(cmd.float_a == Approx(64.0F / 127.0F));
    const std::uint8_t truncated[1] = {0xD0};
    CHECK_FALSE(audio::AudioEngine::midi_message_to_command(truncated, 1, 5, cmd));
}

namespace {
std::vector<float> render_synth(float pressure) {
    audio::BasicSynth synth;
    synth.activate(48000.0, 512);
    std::vector<audio::NoteEvent> ev(2);
    ev[0].type = audio::NoteEventType::ChannelPressure;
    ev[0].velocity = pressure;
    ev[1].type = audio::NoteEventType::NoteOn;
    ev[1].key = 69;
    ev[1].velocity = 0.8F;
    std::vector<float> l(9600, 0.0F);
    std::vector<float> r(9600, 0.0F);
    audio::ProcessContext ctx{};
    ctx.out_l = l.data();
    ctx.out_r = r.data();
    ctx.nframes = 9600;
    ctx.sample_rate = 48000.0;
    ctx.note_events = ev.data();
    ctx.note_event_count = static_cast<std::uint32_t>(ev.size());
    synth.process(ctx);
    return l;
}
} // namespace

TEST_CASE("Aftertouch: the built-in synth adds vibrato with pressure", "[m26][midi][aftertouch]") {
    const auto none = render_synth(0.0F);
    const auto none_again = render_synth(0.0F);
    const auto full = render_synth(1.0F);
    CHECK(none == none_again); // deterministic
    CHECK(none != full);       // pressure changes the sound
    double diff = 0.0;
    for (std::size_t i = 0; i < none.size(); ++i) {
        diff += std::fabs(static_cast<double>(none[i]) - static_cast<double>(full[i]));
    }
    CHECK(diff > 1.0);
}

namespace {
struct Song {
    core::CommandBus bus{core::make_empty_project()};
    std::uint32_t track = 0;
    std::uint32_t clip = 0;
    Song() {
        track = bus.model().tracks.front().track_id;
        clip = bus.create_midi_clip(track, "c", 4.0, 8.0, {{0, 60, 100, 0.0, 1.0}});
    }
};
} // namespace

TEST_CASE("Aftertouch: a pressure lane plays as channel pressure events and resets to zero",
          "[m26][aftertouch][controllers]") {
    Song s;
    REQUIRE(s.bus.set_controller_lane(s.track, s.clip, core::ControllerKind::ChannelPressure, 77,
                                      {{0.0, 0.0F}, {2.0, 1.0F}}));
    const core::ClipModel* clip = s.bus.model().find_clip(s.track, s.clip);
    REQUIRE(clip->controllers.size() == 1);
    CHECK(clip->controllers[0].number == 0); // the number is ignored
    // a second call replaces the same lane (same target whatever number is given)
    REQUIRE(s.bus.set_controller_lane(s.track, s.clip, core::ControllerKind::ChannelPressure, 5,
                                      {{0.0, 0.0F}, {2.0, 1.0F}}));
    CHECK(s.bus.model().find_clip(s.track, s.clip)->controllers.size() == 1);

    audio::AudioGraph graph;
    audio::Graveyard grave;
    graph.prepare(48000.0, 256);
    graph.sync_from_project(s.bus.model());
    std::vector<float> l(256), r(256);
    graph.process_rt(l.data(), r.data(), 256, 48000.0, 120.0, grave);
    const audio::GraphPlan* plan = graph.active_plan_rt();
    REQUIRE(plan != nullptr);
    REQUIRE(plan->schedules.size() == 1);
    std::vector<audio::ScheduledMidiEvent> at;
    for (const auto& e : plan->schedules[0].midi_events) {
        if (e.type == audio::NoteEventType::ChannelPressure) {
            at.push_back(e);
        }
    }
    REQUIRE(at.size() >= 50);
    CHECK(at.front().beat == Approx(4.0));
    CHECK(at.front().velocity == Approx(0.0F));
    CHECK(at.back().beat == Approx(6.0).margin(1e-6));
    CHECK(at.back().velocity == Approx(1.0F)); // [0, 1], not remapped like the bend
    bool reset = false;
    for (const auto& rs : plan->schedules[0].controller_resets) {
        reset = reset || (rs.type == audio::NoteEventType::ChannelPressure && rs.velocity == 0.0F);
    }
    CHECK(reset);
}

TEST_CASE("Aftertouch: lanes survive the project file and a MIDI file round trip", "[m26][aftertouch][controllers]") {
    Song s;
    REQUIRE(s.bus.set_controller_lane(s.track, s.clip, core::ControllerKind::ChannelPressure, 0,
                                      {{0.0, 0.0F}, {2.0, 0.8F}, {4.0, 0.2F}}));
    REQUIRE(s.bus.set_controller_lane(s.track, s.clip, core::ControllerKind::CC, 1, {{0.0, 0.5F}}));

    const auto loaded = core::project_from_json_string(core::project_to_json_string(s.bus.model()), {}, nullptr);
    REQUIRE(loaded.has_value());
    const core::ClipModel* lc = loaded->find_clip(s.track, s.clip);
    REQUIRE(lc != nullptr);
    REQUIRE(lc->controllers.size() == 2);
    CHECK(lc->controllers == s.bus.model().find_clip(s.track, s.clip)->controllers);

    const core::MidiFile file = core::project_to_midi_file(s.bus.model());
    const auto bytes = core::write_midi_file(file);
    // channel pressure is a two-byte message (status 0xD0)
    bool has_d0 = false;
    for (std::size_t i = 0; i + 1 < bytes.size(); ++i) {
        has_d0 = has_d0 || (bytes[i] == 0xD0 && bytes[i + 1] <= 0x7F && i > 14);
    }
    CHECK(has_d0);
    const auto parsed = core::parse_midi_file(bytes);
    REQUIRE(parsed.has_value());
    core::CommandBus dst{core::make_empty_project()};
    const auto ids = dst.import_midi(core::midi_file_to_import(*parsed), true);
    REQUIRE(ids.size() == 1);
    const core::ControllerLane* at = nullptr;
    for (const auto& l : dst.model().find_track(ids[0])->clips[0].controllers) {
        if (l.kind == core::ControllerKind::ChannelPressure) {
            at = &l;
        }
    }
    REQUIRE(at != nullptr);
    CHECK(at->value_at(4.0 + 2.0).value() == Approx(0.8F).margin(0.02F));
    CHECK(at->value_at(4.0 + 4.0).value() == Approx(0.2F).margin(0.02F));
}

TEST_CASE("MIDI recording: mod wheel, pitch bend and pressure played during a take become lanes",
          "[m26][midi][controllers]") {
    audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    bus.set_change_listener([&engine](const core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());
    const std::uint32_t track = bus.model().tracks.front().track_id;
    REQUIRE(bus.set_track_armed(track, true));
    audio::RecordingSession session;
    REQUIRE(audio::start_recording(engine, bus, session, audio::RecordOptions{}) == 1);

    std::vector<float> l(512), r(512);
    const auto run = [&](int blocks) {
        for (int i = 0; i < blocks; ++i) {
            engine.process_block(l.data(), r.data(), 512);
        }
    };
    run(20);
    REQUIRE(engine.transport().is_playing());
    engine.submit_command(audio::EngineCommand::make_note_on(track, 60, 0.8F));
    for (int step = 0; step <= 10; ++step) { // a mod-wheel sweep 0 -> 1 while the note plays
        engine.submit_command(audio::EngineCommand::make_control_change(track, 1, static_cast<float>(step) / 10.0F));
        run(8);
    }
    engine.submit_command(audio::EngineCommand::make_control_change(track, 1, 1.0F)); // unchanged: not recorded twice
    engine.submit_command(audio::EngineCommand::make_pitch_bend(track, -1.0F));
    engine.submit_command(audio::EngineCommand::make_channel_pressure(track, 0.5F));
    run(10);
    engine.submit_command(audio::EngineCommand::make_note_off(track, 60));
    run(4);

    const auto dir = std::filesystem::temp_directory_path() / "baccan_midi_rec_lane_test";
    REQUIRE(audio::stop_recording_and_commit(engine, bus, session, dir) == 1);
    const core::ClipModel& clip = bus.model().find_track(track)->clips.at(0);
    const core::ControllerLane* mod = nullptr;
    const core::ControllerLane* bend = nullptr;
    const core::ControllerLane* pressure = nullptr;
    for (const auto& lane : clip.controllers) {
        (lane.kind == core::ControllerKind::CC ? mod : lane.kind == core::ControllerKind::PitchBend ? bend : pressure) = &lane;
    }
    REQUIRE(mod != nullptr);
    REQUIRE(bend != nullptr);
    REQUIRE(pressure != nullptr);
    CHECK(mod->number == 1);
    CHECK(mod->points.size() == 11); // 0.0 .. 1.0; the repeated 1.0 is not recorded twice
    for (std::size_t i = 1; i < mod->points.size(); ++i) {
        CHECK(mod->points[i].beat > mod->points[i - 1].beat);
        CHECK(mod->points[i].value > mod->points[i - 1].value);
    }
    CHECK(mod->points.back().value == Approx(1.0F));
    REQUIRE(bend->points.size() == 1);
    CHECK(bend->points[0].value == Approx(0.0F)); // full down = 0 in the lane's [0, 1] range
    REQUIRE(pressure->points.size() == 1);
    CHECK(pressure->points[0].value == Approx(0.5F));
    for (const auto& lane : clip.controllers) {
        for (const auto& pt : lane.points) {
            CHECK(pt.point_id != 0);
            CHECK(pt.beat >= 0.0);
            CHECK(pt.beat <= clip.length_beats);
        }
    }
    REQUIRE(bus.undo()); // the clip and its lanes are one undo step
    CHECK(bus.model().find_track(track)->clips.empty());
}
