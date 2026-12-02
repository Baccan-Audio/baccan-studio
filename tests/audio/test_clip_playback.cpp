// "Play only this clip" (AudioEngine::set_clip_playback): the engine driven block by block, without
// an audio device.
#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace audio = baccan::audio;
namespace core = baccan::core;
using Catch::Approx;

namespace {

constexpr std::uint32_t kFrames = 256;

struct Song {
    audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    std::uint32_t lead = 0;
    std::uint32_t bass = 0;
    std::uint32_t verse = 0; ///< on `lead`, beats 4..6, one short note on its first beat
    std::uint32_t drone = 0; ///< on `bass`, beats 0..16, one long note

    Song() {
        engine.graph().prepare(48000.0, kFrames);
        bus.set_change_listener([this](const core::ProjectModel& p) { engine.sync_from_project(p); });
        (void)bus.set_transport_bpm(133.0, false); // beats fall between samples
        lead = bus.create_track(core::TrackCategory::Instrument, "Lead");
        bass = bus.create_track(core::TrackCategory::Instrument, "Bass");
        for (const std::uint32_t track : {lead, bass}) {
            REQUIRE(bus.load_device(track, -1, "builtin.basic_synth"));
        }
        verse = bus.create_midi_clip(lead, "Verse", 4.0, 2.0);
        bus.add_midi_note(lead, verse, 72, 120, 0.0, 0.5);
        drone = bus.create_midi_clip(bass, "Drone", 0.0, 16.0);
        bus.add_midi_note(bass, drone, 36, 120, 0.0, 16.0);
        engine.sync_from_project(bus.model());
        run(4);
    }

    /// The loudest sample of the next `blocks` blocks.
    float run(int blocks) {
        std::array<float, kFrames> l{};
        std::array<float, kFrames> r{};
        float peak = 0.0F;
        for (int i = 0; i < blocks; ++i) {
            engine.process_block(l.data(), r.data(), kFrames);
            for (const float v : l) {
                peak = std::max(peak, std::fabs(v));
            }
        }
        return peak;
    }
    void play(bool on) {
        engine.submit_command(audio::EngineCommand::make_play(on));
    }
    [[nodiscard]] double beat() { return engine.transport().beat_position(); }
};

} // namespace

TEST_CASE("Clip playback: repeats the clip with its track alone, the first note at every pass", "[clip-playback]") {
    Song s;
    REQUIRE(s.engine.set_clip_playback(s.bus.model(), s.lead, s.verse));
    s.run(1);
    CHECK(s.beat() == Approx(4.0).margin(0.01)); // stopped outside the clip: moved to its start
    s.play(true);
    // Two beats at 133 BPM are about 169 blocks. The note lasts the first half beat of each pass.
    int passes = 0;
    int heard = 0;
    double last = s.beat();
    float first_part = s.run(8);
    for (int i = 0; i < 700; ++i) {
        const float peak = s.run(1);
        const double now = s.beat();
        CHECK(now >= 3.999);
        CHECK(now < 6.0);
        if (now < last) {
            ++passes;
            heard += (std::max(peak, s.run(8)) > 0.01F) ? 1 : 0;
        }
        // The bass drone would sound here: only its absence leaves the clip's second half silent.
        if (now > 5.5 && now < 5.9) {
            CHECK(peak < 0.01F);
        }
        last = s.beat();
    }
    CHECK(first_part > 0.01F);
    CHECK(passes >= 3);
    CHECK(heard == passes);

    s.engine.clear_clip_playback();
    s.run(200);
    CHECK(s.beat() > 6.0); // the whole song again
}

TEST_CASE("Clip playback: leaves the project alone and follows the clip", "[clip-playback]") {
    Song s;
    (void)s.bus.set_strip_mute(s.lead, true);
    REQUIRE(s.engine.set_clip_playback(s.bus.model(), s.lead, s.verse));
    s.play(true);
    CHECK(s.run(40) > 0.01F); // heard although muted
    CHECK(s.bus.model().find_track(s.lead)->strip.mute);
    CHECK_FALSE(s.bus.model().find_track(s.lead)->strip.solo);
    CHECK_FALSE(s.bus.model().transport.loop_enabled);

    // An edit syncs the project into the engine: the mode stays, and follows the clip.
    s.bus.add_midi_note(s.lead, s.verse, 76, 100, 1.0, 0.25);
    REQUIRE(s.engine.clip_playback().has_value());
    (void)s.bus.move_resize_clip(s.lead, s.verse, 8.0, 4.0);
    CHECK(s.engine.clip_playback()->start_beat == Approx(8.0));
    CHECK(s.engine.clip_playback()->end_beat == Approx(12.0));
    s.run(4);
    CHECK(s.beat() >= 7.999);

    s.engine.submit_command(audio::EngineCommand::make_stop());
    s.run(2);
    CHECK(s.beat() == Approx(8.0).margin(0.01)); // Stop returns to the clip's start

    s.engine.submit_command(audio::EngineCommand::make_recording(true));
    s.engine.seek_to_beat(1.0);
    s.run(4);
    CHECK(s.beat() < 7.0); // recording plays the whole song
    s.engine.submit_command(audio::EngineCommand::make_recording(false));
    s.run(4);
    CHECK(s.beat() >= 7.999);

    REQUIRE(s.bus.delete_clip(s.lead, s.verse));
    CHECK_FALSE(s.engine.clip_playback().has_value());
    REQUIRE(s.bus.undo());
    CHECK_FALSE(s.engine.clip_playback().has_value());
}

TEST_CASE("Clip playback: other tracks can still be played live", "[clip-playback]") {
    Song s;
    REQUIRE(s.engine.set_clip_playback(s.bus.model(), s.lead, s.verse));
    s.run(200);
    CHECK(s.run(20) < 0.001F); // stopped, nothing plays
    s.engine.submit_command(audio::EngineCommand::make_note_on(s.bass, 40, 0.9F));
    CHECK(s.run(20) > 0.01F);
    s.engine.submit_command(audio::EngineCommand::make_note_off(s.bass, 40));
}

TEST_CASE("Clip playback: only a MIDI clip that can be heard", "[clip-playback]") {
    Song s;
    std::string why;
    CHECK_FALSE(s.engine.set_clip_playback(s.bus.model(), 999, 1, &why));
    CHECK(why.find("no track") != std::string::npos);
    CHECK_FALSE(s.engine.set_clip_playback(s.bus.model(), s.lead, 999, &why));
    CHECK(why.find("no clip") != std::string::npos);
    REQUIRE(s.bus.set_clips_muted({{s.lead, s.verse}}, true));
    CHECK_FALSE(s.engine.set_clip_playback(s.bus.model(), s.lead, s.verse, &why));
    CHECK(why.find("muted") != std::string::npos);
    CHECK_FALSE(s.engine.clip_playback().has_value());
}
