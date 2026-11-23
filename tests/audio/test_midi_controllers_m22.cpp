#include "audio/audio_engine.hpp"
#include "audio/devices/basic_synth.hpp"
#include "audio/engine_command.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <filesystem>
#include <vector>

using namespace baccan::audio;

namespace {

/// Zero-crossing frequency estimate of a mono buffer.
double estimate_hz(const std::vector<float>& x, double sr) {
    int crossings = 0;
    for (std::size_t i = 1; i < x.size(); ++i) {
        if (x[i - 1] <= 0.0F && x[i] > 0.0F) {
            ++crossings;
        }
    }
    return static_cast<double>(crossings) * sr / static_cast<double>(x.size());
}

struct Rig {
    BasicSynth synth;
    double sr = 48000.0;
    Rig() {
        synth.activate(sr, 512);
        // Plain sine-ish tone: default patch, no LFO / unison needed for the checks below.
    }
    std::vector<float> render(std::vector<NoteEvent> events, std::uint32_t frames = 4800) {
        std::vector<float> l(frames, 0.0F);
        std::vector<float> r(frames, 0.0F);
        ProcessContext ctx{};
        ctx.out_l = l.data();
        ctx.out_r = r.data();
        ctx.nframes = frames;
        ctx.sample_rate = sr;
        ctx.note_events = events.data();
        ctx.note_event_count = static_cast<std::uint32_t>(events.size());
        synth.process(ctx);
        return l;
    }
    static NoteEvent note(NoteEventType t, std::uint8_t key, float v = 0.8F) {
        NoteEvent e;
        e.type = t;
        e.key = key;
        e.velocity = v;
        return e;
    }
};

double rms(const std::vector<float>& x) {
    double a = 0.0;
    for (float v : x) {
        a += static_cast<double>(v) * v;
    }
    return std::sqrt(a / static_cast<double>(std::max<std::size_t>(1, x.size())));
}

} // namespace

TEST_CASE("Synth: pitch bend shifts the note, centre restores it", "[m22][midi]") {
    Rig plain;
    const auto flat = plain.render({Rig::note(NoteEventType::NoteOn, 69)}, 9600);
    Rig bent;
    const auto up = bent.render({Rig::note(NoteEventType::PitchBend, 0, 1.0F),
                                 Rig::note(NoteEventType::NoteOn, 69)}, 9600);
    const double f0 = estimate_hz(flat, 48000.0);
    const double f1 = estimate_hz(up, 48000.0);
    REQUIRE(f0 > 300.0);
    // +1 full bend = +2 semitones: ratio 2^(2/12) = 1.122
    CHECK(f1 / f0 > 1.08);
    CHECK(f1 / f0 < 1.16);
}

TEST_CASE("Synth: sustain pedal keeps released notes sounding until it is lifted", "[m22][midi]") {
    const auto tail_level = [](bool pedal) {
        Rig rig;
        std::vector<NoteEvent> first;
        if (pedal) {
            first.push_back(Rig::note(NoteEventType::ControlChange, 64, 1.0F));
        }
        first.push_back(Rig::note(NoteEventType::NoteOn, 60));
        first.push_back(Rig::note(NoteEventType::NoteOff, 60));
        (void)rig.render(first, 4800);
        // long after the key was released: any sustained note is still audible
        std::vector<float> tail;
        for (int i = 0; i < 6; ++i) {
            tail = rig.render({}, 9600);
        }
        return rms(tail);
    };
    const double with_pedal = tail_level(true);
    const double without = tail_level(false);
    CHECK(with_pedal > 0.01);
    CHECK(without < with_pedal * 0.2);

    // Lifting the pedal releases the held note.
    Rig rig;
    (void)rig.render({Rig::note(NoteEventType::ControlChange, 64, 1.0F), Rig::note(NoteEventType::NoteOn, 60),
                      Rig::note(NoteEventType::NoteOff, 60)}, 4800);
    (void)rig.render({Rig::note(NoteEventType::ControlChange, 64, 0.0F)}, 480);
    std::vector<float> tail;
    for (int i = 0; i < 12; ++i) {
        tail = rig.render({}, 9600);
    }
    CHECK(rms(tail) < 0.001);
}

TEST_CASE("Engine: hardware MIDI pitch bend and controllers become engine commands", "[m22][midi]") {
    EngineCommand cmd;
    const std::uint8_t bend_up[3] = {0xE0, 0x7F, 0x7F};  // max bend
    REQUIRE(AudioEngine::midi_message_to_command(bend_up, 3, 7, cmd));
    CHECK(cmd.type == EngineCommandType::PitchBend);
    CHECK(cmd.track_id == 7);
    CHECK(cmd.float_a > 0.99F);
    const std::uint8_t bend_mid[3] = {0xE1, 0x00, 0x40};  // centre (8192), channel 2
    REQUIRE(AudioEngine::midi_message_to_command(bend_mid, 3, 7, cmd));
    CHECK(std::fabs(cmd.float_a) < 1e-4F);
    CHECK(cmd.u8_b == 1);
    const std::uint8_t bend_down[3] = {0xE0, 0x00, 0x00};
    REQUIRE(AudioEngine::midi_message_to_command(bend_down, 3, 7, cmd));
    CHECK(cmd.float_a < -0.99F);
    const std::uint8_t sustain[3] = {0xB0, 64, 127};
    REQUIRE(AudioEngine::midi_message_to_command(sustain, 3, 7, cmd));
    CHECK(cmd.type == EngineCommandType::ControlChange);
    CHECK(cmd.u8_a == 64);
    CHECK(cmd.float_a > 0.99F);
    const std::uint8_t modwheel[3] = {0xB0, 1, 64};
    REQUIRE(AudioEngine::midi_message_to_command(modwheel, 3, 7, cmd));
    CHECK(cmd.u8_a == 1);
    const std::uint8_t panic[3] = {0xB0, 123, 0};
    REQUIRE(AudioEngine::midi_message_to_command(panic, 3, 7, cmd));
    CHECK(cmd.type == EngineCommandType::AllNotesOff);
    const std::uint8_t note_on[3] = {0x90, 60, 100};
    REQUIRE(AudioEngine::midi_message_to_command(note_on, 3, 7, cmd));
    CHECK(cmd.type == EngineCommandType::NoteOn);
    const std::uint8_t note_on_zero[3] = {0x90, 60, 0};
    REQUIRE(AudioEngine::midi_message_to_command(note_on_zero, 3, 7, cmd));
    CHECK(cmd.type == EngineCommandType::NoteOff);
    const std::uint8_t program[2] = {0xC0, 5};
    CHECK_FALSE(AudioEngine::midi_message_to_command(program, 2, 7, cmd));
}

#include "audio/recording_session.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"

TEST_CASE("MIDI recording: armed instrument track captures played notes into a clip", "[m22][midi]") {
    using namespace baccan;
    core::CommandBus bus{core::make_empty_project()};
    AudioEngine engine;
    bus.set_change_listener([&engine](const core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());
    const std::uint32_t track = bus.model().tracks.front().track_id;
    REQUIRE(bus.set_track_armed(track, true)); // instrument tracks can be armed since M22
    CHECK(bus.model().find_track(track)->armed);

    RecordingSession session;
    REQUIRE(start_recording(engine, bus, session, RecordOptions{}) == 1);
    CHECK(session.midi_track == track);
    CHECK(engine.is_capturing_midi());

    std::vector<float> l(512);
    std::vector<float> r(512);
    const auto run = [&](int blocks) {
        for (int i = 0; i < blocks; ++i) {
            engine.process_block(l.data(), r.data(), 512);
        }
    };
    run(20); // the transport starts on the first block (command queue)
    REQUIRE(engine.transport().is_playing());
    engine.submit_command(EngineCommand::make_note_on(track, 60, 0.8F));
    run(100); // ~ 2.1 beats at 120 BPM
    engine.submit_command(EngineCommand::make_note_off(track, 60));
    engine.submit_command(EngineCommand::make_note_on(track, 64, 0.5F)); // still held at stop
    run(20);

    const auto dir = std::filesystem::temp_directory_path() / "baccan_midi_rec_test";
    const std::size_t created = stop_recording_and_commit(engine, bus, session, dir);
    CHECK(created == 1);
    CHECK_FALSE(engine.is_capturing_midi());
    const core::TrackModel* t = bus.model().find_track(track);
    REQUIRE(t->clips.size() == 1);
    const core::ClipModel& c = t->clips[0];
    CHECK(c.kind == core::ClipKind::Midi);
    REQUIRE(c.notes.size() == 2);
    const core::MidiNote* n60 = c.notes[0].pitch == 60 ? &c.notes[0] : &c.notes[1];
    const core::MidiNote* n64 = c.notes[0].pitch == 64 ? &c.notes[0] : &c.notes[1];
    CHECK(n60->velocity >= 100);
    CHECK(n60->velocity <= 104);                      // 0.8 * 127
    CHECK(n60->length_beats > 1.8);
    CHECK(n60->length_beats < 2.5);
    CHECK(n64->start_beat > n60->start_beat + 1.5);   // pressed after the first note ended
    CHECK(c.length_beats >= n64->start_beat + n64->length_beats - 1e-9);
    CHECK(c.length_beats == std::ceil(c.length_beats)); // whole beats
    REQUIRE(bus.undo());                               // one undo step removes the take
    CHECK(bus.model().find_track(track)->clips.empty());
}

TEST_CASE("MIDI recording: nothing played gives no clip", "[m22][midi]") {
    using namespace baccan;
    core::CommandBus bus{core::make_empty_project()};
    AudioEngine engine;
    engine.sync_from_project(bus.model());
    const std::uint32_t track = bus.model().tracks.front().track_id;
    REQUIRE(bus.set_track_armed(track, true));
    RecordingSession session;
    REQUIRE(start_recording(engine, bus, session, RecordOptions{}) == 1);
    std::vector<float> l(512);
    std::vector<float> r(512);
    for (int i = 0; i < 10; ++i) {
        engine.process_block(l.data(), r.data(), 512);
    }
    CHECK(stop_recording_and_commit(engine, bus, session, std::filesystem::temp_directory_path() / "baccan_midi_rec_test2") == 0);
    CHECK(bus.model().find_track(track)->clips.empty());
}

TEST_CASE("MIDI recording: a take is linear across a loop wrap and survives Stop's rewind", "[m22][midi]") {
    using namespace baccan;
    core::CommandBus bus{core::make_empty_project()};
    AudioEngine engine;
    bus.set_change_listener([&engine](const core::ProjectModel& p) { engine.sync_from_project(p); });
    REQUIRE(bus.set_transport_loop(true, 0.0, 16.0));
    engine.sync_from_project(bus.model());
    engine.submit_command(EngineCommand::make_loop(true, 0.0F, 16.0F));
    const std::uint32_t track = bus.model().tracks.front().track_id;
    REQUIRE(bus.set_track_armed(track, true));

    std::vector<float> l(512);
    std::vector<float> r(512);
    const auto run = [&](int blocks) {
        for (int i = 0; i < blocks; ++i) {
            engine.process_block(l.data(), r.data(), 512);
        }
    };
    engine.submit_command(EngineCommand::make_seek_samples(engine.transport().beats_to_samples(8.0)));
    run(1);

    RecordingSession session;
    REQUIRE(start_recording(engine, bus, session, RecordOptions{}) == 1);
    run(2);
    engine.submit_command(EngineCommand::make_note_on(track, 60, 0.8F));
    run(100);                                        // ~ 2.1 beats: still before the wrap (beat ~10)
    engine.submit_command(EngineCommand::make_note_off(track, 60));
    run(120);                                        // beat ~15
    engine.submit_command(EngineCommand::make_note_on(track, 64, 0.8F));
    run(80);                                         // wraps at 16 and keeps going
    engine.submit_command(EngineCommand::make_note_off(track, 64));
    engine.submit_command(EngineCommand::make_note_on(track, 67, 0.8F)); // held when Stop is pressed
    run(100);
    REQUIRE(engine.transport().beat_position() < 8.0); // the loop did wrap

    // Same order as the Stop button: rewind first, commit after.
    engine.submit_command(EngineCommand::make_stop());
    run(1);
    const std::size_t created = stop_recording_and_commit(
        engine, bus, session, std::filesystem::temp_directory_path() / "baccan_midi_rec_test3");
    REQUIRE(created == 1);
    const core::ClipModel& c = bus.model().find_track(track)->clips[0];
    REQUIRE(c.notes.size() == 3);
    for (const auto& n : c.notes) {
        CHECK(n.start_beat >= 0.0);                  // never before the clip start
        CHECK(n.length_beats > 1.0);                 // no note collapsed to the minimum length
    }
    const auto find = [&](std::uint8_t pitch) -> const core::MidiNote& {
        for (const auto& n : c.notes) {
            if (n.pitch == pitch) {
                return n;
            }
        }
        FAIL("note missing");
        return c.notes[0];
    };
    CHECK(find(64).start_beat > find(60).start_beat + 4.0); // after the first, in take time
    CHECK(find(67).start_beat > find(64).start_beat);        // played after the wrap, still later
    CHECK(c.length_beats >= find(67).start_beat + find(67).length_beats - 1e-9);
}
