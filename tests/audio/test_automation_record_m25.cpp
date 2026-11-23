// M25 stage 3: automation recording, send-level lanes and lane override.
#include "audio/audio_engine.hpp"
#include "audio/automation_recorder.hpp"
#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <vector>

using namespace baccan;
using Catch::Approx;

namespace {

struct Rig {
    audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    double now = 0.0;
    audio::AutomationRecorder rec{engine, bus, [this] { return now; }};
    std::uint32_t track = 0;
    std::uint32_t aux = 0;
    std::vector<float> l = std::vector<float>(256), r = std::vector<float>(256);

    Rig() {
        engine.graph().prepare(48000.0, 256);
        bus.set_change_listener([this](const core::ProjectModel& p) { engine.sync_from_project(p); });
        bus.set_edit_observer([this](const core::CommandBus::ParamEdit& e) { rec.on_edit(e); });
        track = bus.model().tracks.front().track_id;
        aux = bus.create_track(core::TrackCategory::Aux, "Verb", 0x408CE6FF, "");
        engine.sync_from_project(bus.model());
        engine.process_block(l.data(), r.data(), 256); // install the plan
    }
    /// plays `beats` of music (blocks of 256 frames), pumping the recorder after each block
    void play(double beats) {
        const auto frames = static_cast<std::uint64_t>(beats * 24000.0);
        for (std::uint64_t f = 0; f < frames; f += 256) {
            engine.process_block(l.data(), r.data(), 256);
            now += 256.0 / 48000.0;
            rec.pump();
        }
    }
    [[nodiscard]] const core::AutomationLane* lane(core::AutomationTargetKind kind, int slot = -1,
                                                  std::uint32_t param = 0) const {
        for (const auto& ln : bus.model().find_track(track)->automation_lanes) {
            if (ln.target_kind == kind && ln.slot_index == slot && ln.param_id == param) {
                return &ln;
            }
        }
        return nullptr;
    }
};

} // namespace

TEST_CASE("Automation recording: Write captures fader moves into one lane, one undo step",
          "[audio][m25][automation]") {
    Rig s;
    s.engine.transport().set_playing(true);
    s.rec.set_mode(audio::AutomationRecordMode::Write);
    REQUIRE(s.bus.model().find_track(s.track)->automation_lanes.empty());

    s.play(1.0);
    for (int i = 0; i < 8; ++i) { // the hand moves the fader down while the song plays
        REQUIRE(s.bus.set_strip_gain_db(s.track, -3.0F * static_cast<float>(i), true));
        s.play(0.5);
    }
    s.engine.transport().set_playing(false);
    s.rec.pump();

    const auto* lane = s.lane(core::AutomationTargetKind::StripGain);
    REQUIRE(lane != nullptr);
    REQUIRE(lane->points.size() >= 8);
    CHECK(lane->points.front().beat == Approx(1.0).margin(0.05));
    CHECK(lane->points.front().value == Approx(core::gain_db_to_automation_norm(0.0F)));
    CHECK(lane->points.back().value == Approx(core::gain_db_to_automation_norm(-21.0F)).margin(1e-4));
    CHECK(lane->points.back().beat >= 4.5); // Write holds the last value until the stop
    for (std::size_t i = 1; i < lane->points.size(); ++i) {
        CHECK(lane->points[i].beat >= lane->points[i - 1].beat);
    }
    CHECK(s.rec.open_passes() == 0);

    // the whole take is one undo step (the lane and its points); the fader edits come before it
    const auto lanes_before_undo = s.bus.model().find_track(s.track)->automation_lanes.size();
    REQUIRE(lanes_before_undo == 1);
    REQUIRE(s.bus.undo());
    CHECK(s.bus.model().find_track(s.track)->automation_lanes.empty());
}

TEST_CASE("Automation recording: nothing is recorded when off or when the transport is stopped",
          "[audio][m25][automation]") {
    Rig s;
    s.engine.transport().set_playing(true);
    s.play(0.5);
    REQUIRE(s.bus.set_strip_pan(s.track, 0.5F, false)); // mode Off
    s.rec.set_mode(audio::AutomationRecordMode::Write);
    s.engine.transport().set_playing(false);
    REQUIRE(s.bus.set_strip_pan(s.track, -0.5F, false)); // stopped
    s.rec.pump();
    CHECK(s.bus.model().find_track(s.track)->automation_lanes.empty());
}

TEST_CASE("Automation recording: Touch ends after the hand leaves and the lane takes over again",
          "[audio][m25][automation]") {
    Rig s;
    // an existing volume lane: flat at 0.5 for the whole song
    REQUIRE(s.bus.set_automation_lane_points(s.track, core::AutomationTargetKind::StripGain, -1, 0,
                                             {{0.0, 0.5F}, {16.0, 0.5F}}, true) != 0);
    const std::uint32_t lane_id = s.lane(core::AutomationTargetKind::StripGain)->lane_id;
    s.engine.transport().set_playing(true);
    s.rec.set_mode(audio::AutomationRecordMode::Touch);
    s.play(2.0);

    REQUIRE(s.bus.set_strip_gain_db(s.track, -40.0F, true));
    s.engine.process_block(s.l.data(), s.r.data(), 256);
    CHECK(s.engine.graph().lane_overridden_rt(lane_id)); // the lane stands aside while touched
    s.play(0.5);
    REQUIRE(s.bus.set_strip_gain_db(s.track, -50.0F, true));
    s.play(0.5);
    CHECK(s.rec.open_passes() == 1); // still touching (edits within 0.4 s of each other?)
    s.now += 1.0;                    // the hand leaves
    s.rec.pump();
    CHECK(s.rec.open_passes() == 0);
    s.engine.process_block(s.l.data(), s.r.data(), 256);
    CHECK_FALSE(s.engine.graph().lane_overridden_rt(lane_id)); // the lane resumes

    const auto* lane = s.lane(core::AutomationTargetKind::StripGain);
    REQUIRE(lane != nullptr);
    // points before the touch and after it are kept, the touched span is replaced
    CHECK(lane->points.front().beat == Approx(0.0));
    CHECK(lane->points.front().value == Approx(0.5F));
    CHECK(lane->points.back().beat == Approx(16.0));
    CHECK(lane->points.back().value == Approx(0.5F));
    bool saw_touch = false;
    for (const auto& p : lane->points) {
        if (p.beat > 1.9 && p.beat < 3.5) {
            saw_touch = true;
            CHECK(p.value < 0.5F);
        }
    }
    CHECK(saw_touch);
}

TEST_CASE("Automation recording: device parameters and send levels", "[audio][m25][automation]") {
    Rig s;
    REQUIRE(s.bus.load_device(s.track, 0, "baccan.compressor"));
    s.engine.transport().set_playing(true);
    s.rec.set_mode(audio::AutomationRecordMode::Write);
    s.play(0.5);
    REQUIRE(s.bus.set_device_param(s.track, 0, 0, 0.25F, true)); // Threshold of the compressor
    REQUIRE(s.bus.configure_send(s.track, 0, s.aux, -12.0F, false, true, true));
    s.play(1.0);
    REQUIRE(s.bus.set_device_param(s.track, 0, 0, 0.75F, true));
    s.play(1.0);
    s.engine.transport().set_playing(false);
    s.rec.pump();

    const auto* dev = s.lane(core::AutomationTargetKind::DeviceParam, 0, 0);
    REQUIRE(dev != nullptr);
    CHECK(dev->points.back().value == Approx(0.75F));
    const auto* snd = s.lane(core::AutomationTargetKind::SendGain, 0, 0);
    REQUIRE(snd != nullptr);
    CHECK(snd->points.front().value == Approx(core::gain_db_to_automation_norm(-12.0F)));
}

TEST_CASE("Send-level automation drives the send and survives save / load", "[audio][m25][automation]") {
    core::CommandBus bus{core::make_empty_project()};
    const std::uint32_t t = bus.model().tracks.front().track_id;
    const std::uint32_t aux = bus.create_track(core::TrackCategory::Aux, "Verb", 0x408CE6FF, "");
    REQUIRE(bus.configure_send(t, 0, aux, -6.0F, false, true, false));
    // send level: 0.0 = -60 dB at beat 0, 1.0 = +6 dB at beat 4
    REQUIRE(bus.set_automation_lane_points(t, core::AutomationTargetKind::SendGain, 0, 0,
                                           {{0.0, 0.0F}, {4.0, 1.0F}}, true) != 0);

    const auto loaded = core::project_from_json_string(core::project_to_json_string(bus.model()), {}, nullptr);
    REQUIRE(loaded.has_value());
    CHECK(*loaded == bus.model());

    audio::AudioEngine engine;
    engine.graph().prepare(48000.0, 256);
    engine.sync_from_project(bus.model());
    engine.transport().set_playing(true);
    std::vector<float> l(256), r(256);
    for (int i = 0; i < 400; ++i) { // ~2.1 s = 4.3 beats
        engine.process_block(l.data(), r.data(), 256);
    }
    const float db = engine.graph().find_strip(t)->send(0).gain_db.load();
    CHECK(db > -10.0F); // it moved up from -60 towards +6 dB following the lane
    CHECK(db <= 6.0F);
}

TEST_CASE("A suspended lane does not drive its parameter", "[audio][m25][automation]") {
    core::CommandBus bus{core::make_empty_project()};
    const std::uint32_t t = bus.model().tracks.front().track_id;
    REQUIRE(bus.set_automation_lane_points(t, core::AutomationTargetKind::StripGain, -1, 0,
                                           {{0.0, 0.1F}, {8.0, 0.1F}}, true) != 0);
    const std::uint32_t lane_id = bus.model().find_track(t)->automation_lanes[0].lane_id;
    audio::AudioEngine engine;
    engine.graph().prepare(48000.0, 256);
    engine.sync_from_project(bus.model());
    engine.transport().set_playing(true);
    std::vector<float> l(256), r(256);
    engine.process_block(l.data(), r.data(), 256);
    CHECK(engine.graph().find_strip(t)->gain_db() == Approx(core::automation_norm_to_gain_db(0.1F)));

    engine.graph().find_strip(t)->set_gain_db(-1.0F); // "the hand"
    engine.submit_command(audio::EngineCommand::make_automation_override(lane_id, true));
    engine.process_block(l.data(), r.data(), 256);
    CHECK(engine.graph().find_strip(t)->gain_db() == Approx(-1.0F));
    engine.submit_command(audio::EngineCommand::make_automation_override(lane_id, false));
    engine.process_block(l.data(), r.data(), 256);
    CHECK(engine.graph().find_strip(t)->gain_db() == Approx(core::automation_norm_to_gain_db(0.1F)));
}
