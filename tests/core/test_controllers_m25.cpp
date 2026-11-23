// M25 stage 4: CC and pitch-bend lanes in MIDI clips: model, edits, playback schedule, SMF.
#include "audio/audio_graph.hpp"
#include "core/command_bus.hpp"
#include "core/midi_file.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <vector>

using namespace baccan::core;
using Catch::Approx;

namespace {

struct Song {
    CommandBus bus{make_empty_project()};
    std::uint32_t track = 0;
    std::uint32_t clip = 0;
    Song() {
        track = bus.model().tracks.front().track_id;
        clip = bus.create_midi_clip(track, "c", 4.0, 8.0, {{0, 60, 100, 0.0, 1.0}});
    }
    [[nodiscard]] const ControllerLane* lane(std::uint32_t clip_id, ControllerKind k, std::uint8_t n = 1) const {
        const ClipModel* c = bus.model().find_clip(track, clip_id);
        for (const auto& l : c->controllers) {
            if (l.same_target(k, n)) {
                return &l;
            }
        }
        return nullptr;
    }
};

} // namespace

TEST_CASE("Controller lanes: curve, edits and undo", "[core][m25][controllers]") {
    Song s;
    REQUIRE(s.bus.set_controller_lane(s.track, s.clip, ControllerKind::CC, 1, {{4.0, 1.0F}, {0.0, 0.0F}, {2.0, 2.0F}}));
    const ControllerLane* l = s.lane(s.clip, ControllerKind::CC);
    REQUIRE(l != nullptr);
    REQUIRE(l->points.size() == 3);
    CHECK(l->points[0].beat == Approx(0.0)); // sorted
    CHECK(l->points[2].value == Approx(1.0F)); // clamped to 0..1 (the 2.0 became 1.0)
    CHECK(l->value_at(1.0).value() == Approx(0.5F).margin(0.01F));
    CHECK(l->value_at(-1.0).value() == Approx(0.0F));
    CHECK(l->value_at(99.0).value() == Approx(1.0F));
    CHECK_FALSE(ControllerLane{}.value_at(0.0).has_value());

    const std::uint32_t pid = s.bus.add_controller_point(s.track, s.clip, ControllerKind::CC, 1, 3.0, 0.25F);
    REQUIRE(pid != 0);
    CHECK(s.bus.move_controller_point(s.track, s.clip, ControllerKind::CC, 1, pid, 3.5, 0.75F));
    CHECK(s.bus.delete_controller_point(s.track, s.clip, ControllerKind::CC, 1, pid));
    CHECK_FALSE(s.bus.delete_controller_point(s.track, s.clip, ControllerKind::CC, 1, pid));
    CHECK(s.bus.add_controller_point(s.track, s.clip, ControllerKind::PitchBend, 0, 1.0, 0.5F) != 0);
    REQUIRE(s.lane(s.clip, ControllerKind::PitchBend) != nullptr);

    // lanes live on MIDI clips of instrument tracks only
    CHECK_FALSE(s.bus.set_controller_lane(s.track, 9999, ControllerKind::CC, 1, {{0.0, 0.0F}}));
    // removing a lane, then undoing it
    CHECK(s.bus.set_controller_lane(s.track, s.clip, ControllerKind::CC, 1, {}));
    CHECK(s.lane(s.clip, ControllerKind::CC) == nullptr);
    REQUIRE(s.bus.undo());
    CHECK(s.lane(s.clip, ControllerKind::CC) != nullptr);

    // file round trip; clips without lanes write no key
    const auto loaded = project_from_json_string(project_to_json_string(s.bus.model()), {}, nullptr);
    REQUIRE(loaded.has_value());
    CHECK(*loaded == s.bus.model());
    Song plain;
    CHECK(project_to_json_string(plain.bus.model()).find("controllers") == std::string::npos);
}

TEST_CASE("Controller lanes: split, trim and merge keep the curve", "[core][m25][controllers]") {
    Song s;
    REQUIRE(s.bus.set_controller_lane(s.track, s.clip, ControllerKind::CC, 1, {{0.0, 0.0F}, {8.0, 1.0F}}));
    const auto sample = [&](double song_beat) {
        // the value a listener would get at `song_beat`: from the clip that covers it
        for (const ClipModel& c : s.bus.model().find_track(s.track)->clips) {
            if (song_beat >= c.start_beat && song_beat < c.start_beat + c.length_beats) {
                for (const auto& l : c.controllers) {
                    if (l.same_target(ControllerKind::CC, 1)) {
                        return l.value_at(song_beat - c.start_beat).value_or(-1.0F);
                    }
                }
            }
        }
        return -1.0F;
    };
    const std::uint32_t right = s.bus.split_clip(s.track, s.clip, 7.0); // 3 beats into the clip
    REQUIRE(right != 0);
    for (double b : {4.5, 6.0, 6.99, 7.0, 8.0, 10.0, 11.9}) {
        CHECK(sample(b) == Approx(static_cast<float>((b - 4.0) / 8.0)).margin(0.02F));
    }
    const ControllerLane* r = s.lane(right, ControllerKind::CC);
    REQUIRE(r != nullptr);
    CHECK(r->points.front().beat == Approx(0.0));
    CHECK(r->points.front().value == Approx(3.0F / 8.0F).margin(0.01F));

    // trimming the right piece keeps the value at its new edge
    REQUIRE(s.bus.trim_clip_start(s.track, right, 9.0));
    CHECK(sample(9.0) == Approx(0.625F).margin(0.02F));
    REQUIRE(s.bus.undo());

    // merging rejoins them
    CHECK(s.bus.merge_clips(s.track, {s.clip, right}) == s.clip);
    for (double b : {4.5, 7.0, 8.0, 11.9}) {
        CHECK(sample(b) == Approx(static_cast<float>((b - 4.0) / 8.0)).margin(0.02F));
    }
}

TEST_CASE("Controller lanes: playback schedule and reset", "[audio][m25][controllers]") {
    using namespace baccan::audio;
    Song s;
    REQUIRE(s.bus.set_controller_lane(s.track, s.clip, ControllerKind::CC, 1, {{0.0, 0.0F}, {4.0, 1.0F}}));
    REQUIRE(s.bus.set_controller_lane(s.track, s.clip, ControllerKind::PitchBend, 0, {{0.0, 0.5F}, {1.0, 1.0F}}));
    AudioGraph graph;
    Graveyard grave;
    graph.prepare(48000.0, 256);
    graph.sync_from_project(s.bus.model());
    std::vector<float> l(256), r(256);
    graph.process_rt(l.data(), r.data(), 256, 48000.0, 120.0, grave); // install the plan
    const GraphPlan* plan = graph.active_plan_rt();
    REQUIRE(plan != nullptr);
    REQUIRE(plan->schedules.size() == 1);
    const auto& ev = plan->schedules[0].midi_events;

    std::vector<ScheduledMidiEvent> cc;
    std::vector<ScheduledMidiEvent> bend;
    for (const auto& e : ev) {
        if (e.type == NoteEventType::ControlChange) {
            cc.push_back(e);
        } else if (e.type == NoteEventType::PitchBend) {
            bend.push_back(e);
        }
    }
    REQUIRE(cc.size() >= 100); // 0 -> 1 in 127 steps over 4 beats (capped at 1/64 beat spacing)
    CHECK(cc.front().beat == Approx(4.0));     // clip start 4.0 + point 0
    CHECK(cc.front().key == 1);
    CHECK(cc.front().velocity == Approx(0.0F));
    CHECK(cc.back().beat == Approx(8.0).margin(1e-6));
    CHECK(cc.back().velocity == Approx(1.0F));
    for (std::size_t i = 1; i < cc.size(); ++i) {
        CHECK(cc[i].beat >= cc[i - 1].beat);
        CHECK(cc[i].velocity >= cc[i - 1].velocity); // a rising curve never sends a lower value
        CHECK(cc[i].velocity != cc[i - 1].velocity);  // and only where the 7-bit value changes
    }
    REQUIRE_FALSE(bend.empty());
    CHECK(bend.front().velocity == Approx(0.0F).margin(1e-3F));  // 0.5 -> centre (0 in [-1, 1])
    CHECK(bend.back().velocity == Approx(1.0F).margin(1e-3F));

    // rest values to restore on stop: pitch bend centre and mod wheel off
    bool saw_bend = false;
    bool saw_mod = false;
    for (const auto& rs : plan->schedules[0].controller_resets) {
        saw_bend = saw_bend || (rs.type == NoteEventType::PitchBend && rs.velocity == 0.0F);
        saw_mod = saw_mod || (rs.type == NoteEventType::ControlChange && rs.key == 1 && rs.velocity == 0.0F);
    }
    CHECK(saw_bend);
    CHECK(saw_mod);
}

TEST_CASE("Controller lanes survive a MIDI file round trip, dense streams are thinned",
          "[core][m25][controllers]") {
    Song s;
    REQUIRE(s.bus.set_controller_lane(s.track, s.clip, ControllerKind::CC, 1, {{0.0, 0.0F}, {4.0, 1.0F}, {6.0, 0.25F}}));
    REQUIRE(s.bus.set_controller_lane(s.track, s.clip, ControllerKind::PitchBend, 0, {{1.0, 0.5F}, {2.0, 0.9F}}));
    const MidiFile file = project_to_midi_file(s.bus.model());
    const auto parsed = parse_midi_file(write_midi_file(file));
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->tracks.size() == 1);
    CHECK_FALSE(parsed->tracks[0].controllers.empty());

    CommandBus dst{make_empty_project()};
    const auto ids = dst.import_midi(midi_file_to_import(*parsed), true);
    REQUIRE(ids.size() == 1);
    const ClipModel& clip = dst.model().find_track(ids[0])->clips[0];
    const ControllerLane* mod = nullptr;
    const ControllerLane* bend = nullptr;
    for (const auto& l : clip.controllers) {
        (l.kind == ControllerKind::CC ? mod : bend) = &l;
    }
    REQUIRE(mod != nullptr);
    REQUIRE(bend != nullptr);
    // imported clip starts at song beat 0: lane beats are song beats (clip started at 4)
    for (double b : {4.0, 5.0, 6.0, 8.0, 10.0}) {
        const float want = ControllerLane{ControllerKind::CC, 1, {{0, 4.0, 0.0F}, {0, 8.0, 1.0F}, {0, 10.0, 0.25F}}}.value_at(b).value();
        CHECK(mod->value_at(b).value() == Approx(want).margin(0.03F));
    }
    CHECK(bend->value_at(5.0).value() == Approx(0.5F).margin(0.01F));
    CHECK(bend->value_at(6.0).value() == Approx(0.9F).margin(0.01F));

    // a dense mod-wheel sweep (one event every tick) does not become thousands of points
    MidiFile dense;
    dense.ppq = 480;
    MidiFileTrack t;
    t.notes.push_back({0, 480, 60, 100, 0});
    for (std::uint64_t k = 0; k < 4000; ++k) {
        t.controllers.push_back({k, ControllerKind::CC, 1, 0, static_cast<float>(k) / 3999.0F});
    }
    dense.tracks.push_back(t);
    const MidiImport imp = midi_file_to_import(dense);
    REQUIRE(imp.tracks[0].controllers.size() == 1);
    CHECK(imp.tracks[0].controllers[0].points.size() < 400);
    CHECK(imp.tracks[0].controllers[0].points.back().value == Approx(1.0F));
}
