// M25 stage 5: MIDI learn.
#include "audio/audio_engine.hpp"
#include "audio/midi_learn.hpp"
#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>

using namespace baccan;
using Catch::Approx;
using audio::MidiLearn;

namespace {

struct Rig {
    audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    double now = 0.0;
    audio::MidiLearn learn{engine, bus, [this] { return now; }};
    std::uint32_t track = 0;
    Rig() {
        engine.graph().prepare(48000.0, 256);
        bus.set_change_listener([this](const core::ProjectModel& p) { engine.sync_from_project(p); });
        track = bus.model().tracks.front().track_id;
        REQUIRE(bus.load_device(track, 0, "baccan.compressor"));
        engine.sync_from_project(bus.model());
        learn.pump();
    }
    void cc(int channel, int number, int value) {
        const std::array<std::uint8_t, 3> msg{static_cast<std::uint8_t>(0xB0 | channel), static_cast<std::uint8_t>(number),
                                              static_cast<std::uint8_t>(value)};
        engine.handle_midi_message_rt(msg.data(), msg.size());
    }
    [[nodiscard]] static MidiLearn::Target gain(std::uint32_t t) { return {core::AutomationTargetKind::StripGain, t, -1, 0}; }
    [[nodiscard]] static MidiLearn::Target thresh(std::uint32_t t) { return {core::AutomationTargetKind::DeviceParam, t, 0, 0}; }
};

} // namespace

TEST_CASE("MIDI learn: the next control change binds, then it moves the parameter", "[audio][m25][learn]") {
    Rig s;
    s.learn.start_learning(Rig::gain(s.track));
    REQUIRE(s.learn.is_learning());
    s.cc(2, 21, 64);       // channel 3, CC 21: learned (and not applied)
    s.learn.pump();
    CHECK_FALSE(s.learn.is_learning());
    const auto* m = s.learn.mapping_for(Rig::gain(s.track));
    REQUIRE(m != nullptr);
    CHECK(m->cc == 21);
    CHECK(m->channel == 2);
    CHECK(s.bus.model().find_track(s.track)->strip.gain_db == Approx(0.0F)); // learning did not move it

    s.cc(2, 21, 127);
    s.learn.pump();
    CHECK(s.bus.model().find_track(s.track)->strip.gain_db == Approx(6.0F));
    s.cc(2, 21, 0);
    s.learn.pump();
    CHECK(s.bus.model().find_track(s.track)->strip.gain_db == Approx(-60.0F));
    s.cc(2, 21, 100);
    s.learn.pump();
    CHECK(s.bus.model().find_track(s.track)->strip.gain_db == Approx(core::automation_norm_to_gain_db(100.0F / 127.0F)));

    // another channel is not consumed: it still goes to the instrument (nothing is queued)
    s.cc(5, 21, 10);
    audio::AudioEngine::MidiCcEvent ev;
    CHECK_FALSE(s.engine.pop_midi_cc(ev));
    // an unrelated controller too
    s.cc(2, 1, 64);
    CHECK_FALSE(s.engine.pop_midi_cc(ev));
}

TEST_CASE("MIDI learn: device parameters, one undo step per gesture, replace and forget",
          "[audio][m25][learn]") {
    Rig s;
    s.learn.start_learning(Rig::thresh(s.track));
    s.learn.inject_cc(0, 74, 1); // same path as hardware
    const auto* m = s.learn.mapping_for(Rig::thresh(s.track));
    REQUIRE(m != nullptr);
    const std::uint32_t first_id = m->mapping_id;

    const auto threshold = [&]() {
        for (const auto& [id, val] : s.bus.model().find_track(s.track)->inserts[0]->params) {
            if (id == 0) {
                return val;
            }
        }
        return -1.0F;
    };
    // a sweep (fast CCs) is one undo step; after a pause the next move starts another
    for (int v = 0; v <= 100; v += 10) {
        s.learn.inject_cc(0, 74, static_cast<std::uint8_t>(v));
        s.now += 0.01;
        s.learn.pump();
    }
    CHECK(threshold() == Approx(100.0F / 127.0F));
    s.now += 1.0;
    s.learn.pump(); // the hand paused
    s.learn.inject_cc(0, 74, 20);
    CHECK(threshold() == Approx(20.0F / 127.0F));
    REQUIRE(s.bus.undo()); // only the move after the pause
    CHECK(threshold() == Approx(100.0F / 127.0F));
    REQUIRE(s.bus.undo()); // the whole sweep
    CHECK(threshold() != Approx(100.0F / 127.0F));

    // learning the same parameter again replaces its mapping (new CC)
    s.learn.start_learning(Rig::thresh(s.track));
    s.learn.inject_cc(1, 33, 5);
    const auto* m2 = s.learn.mapping_for(Rig::thresh(s.track));
    REQUIRE(m2 != nullptr);
    CHECK(m2->cc == 33);
    CHECK(s.bus.model().midi_mappings.size() == 1);
    CHECK(m2->mapping_id != first_id);

    // learning can be cancelled; forgetting unbinds and the controller goes back to the instrument
    s.learn.start_learning(Rig::gain(s.track));
    s.learn.cancel_learning();
    CHECK_FALSE(s.learn.is_learning());
    REQUIRE(s.bus.remove_midi_mapping(m2->mapping_id));
    s.learn.pump(); // refreshes the engine's table
    s.cc(1, 33, 99);
    audio::AudioEngine::MidiCcEvent ev;
    CHECK_FALSE(s.engine.pop_midi_cc(ev));
}

TEST_CASE("MIDI learn: mappings are saved, any-channel mappings, and die with their track",
          "[core][m25][learn]") {
    core::CommandBus bus{core::make_empty_project()};
    const std::uint32_t t = bus.model().tracks.front().track_id;
    const std::uint32_t aux = bus.create_track(core::TrackCategory::Aux, "Verb", 0x408CE6FF, "");
    REQUIRE(bus.configure_send(t, 0, aux, -6.0F, false, true, false));
    REQUIRE(bus.add_midi_mapping(7, -1, core::AutomationTargetKind::StripPan, t, -1, 0) != 0);
    REQUIRE(bus.add_midi_mapping(8, 3, core::AutomationTargetKind::SendGain, t, 0, 0) != 0);
    REQUIRE(bus.add_midi_mapping(9, 0, core::AutomationTargetKind::StripGain, 0, -1, 0) != 0); // Master
    CHECK_FALSE(bus.add_midi_mapping(200, 0, core::AutomationTargetKind::StripGain, t, -1, 0));  // bad CC
    CHECK_FALSE(bus.add_midi_mapping(1, 16, core::AutomationTargetKind::StripGain, t, -1, 0));   // bad channel
    CHECK_FALSE(bus.add_midi_mapping(1, 0, core::AutomationTargetKind::StripGain, 9999, -1, 0)); // no such track

    const auto loaded = core::project_from_json_string(core::project_to_json_string(bus.model()), {}, nullptr);
    REQUIRE(loaded.has_value());
    CHECK(*loaded == bus.model());
    CHECK(loaded->midi_mappings.size() == 3);

    core::CommandBus plain{core::make_empty_project()};
    CHECK(core::project_to_json_string(plain.model()).find("midi_mappings") == std::string::npos);

    REQUIRE(bus.remove_track(t)); // the track's mappings go with it, the Master's stays
    CHECK(bus.model().midi_mappings.size() == 1);
    REQUIRE(bus.undo());
    CHECK(bus.model().midi_mappings.size() == 3);
    CHECK(bus.clear_midi_mappings());
    CHECK_FALSE(bus.clear_midi_mappings());
}
