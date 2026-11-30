// D-022: audio clips and the project tempo - the clip mapping, the CommandBus command, clip editing
// and the project file.
#include "core/audio_stretch.hpp"
#include "core/clip_channels.hpp"
#include "core/clip_tempo.hpp"
#include "core/command_bus.hpp"
#include "core/pitch_edit.hpp"
#include "core/project_io.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <filesystem>
#include <memory>
#include <string>

#include <unistd.h>

using namespace baccan::core;
using Catch::Approx;

namespace {

constexpr std::uint32_t kSr = 48000;

std::shared_ptr<const AudioClipBuffer> ramp_audio(double seconds) {
    auto b = std::make_shared<AudioClipBuffer>();
    b->sample_rate = kSr;
    const auto frames = static_cast<std::size_t>(seconds * kSr);
    b->samples_l.resize(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        b->samples_l[i] = static_cast<float>(i % 97U) / 97.0F;
    }
    b->samples_r = b->samples_l;
    return b;
}

struct Fixture {
    CommandBus bus;
    std::uint32_t track = bus.create_track(TrackCategory::Audio, "Audio", 0xE0A030FFU, "");

    /// A clip as recorded at 120 BPM: `seconds` of audio from `start`, following the tempo.
    std::uint32_t recorded(double start, double seconds, double bpm = 120.0) {
        return bus.create_audio_clip(track, "take", start, seconds * bpm / 60.0, "", ramp_audio(seconds), 0.0, 1.0,
                                     true, SourceTempo{bpm, {}}, true);
    }
    /// An imported file: natural speed, unknown tempo.
    std::uint32_t imported(double start, double length_beats, double seconds, double offset = 0.0,
                           double rate = 1.0) {
        return bus.create_audio_clip(track, "file", start, length_beats, "", ramp_audio(seconds), offset, rate, true);
    }
    [[nodiscard]] const ClipModel& get(std::uint32_t id) const { return *bus.model().find_clip(track, id); }
    [[nodiscard]] TempoMap tempo() const { return bus.model().transport.tempo_map(); }
    /// The source second the clip plays `beats` after its start.
    [[nodiscard]] double source(std::uint32_t id, double beats) const {
        return ClipTimeline(get(id), tempo()).source_at_beat(get(id).start_beat + beats);
    }
    int apply(std::uint32_t id, const ClipTempoChange& change) {
        return bus.set_clips_tempo({{track, id, 0.0}}, change);
    }
};

} // namespace

TEST_CASE("A followed clip keeps its beats and plays faster at a higher tempo", "[tempo-follow]") {
    Fixture f;
    const auto id = f.recorded(4.0, 4.0); // 8 beats at 120
    CHECK(f.source(id, 2.0) == Approx(1.0));
    REQUIRE(f.bus.set_transport_bpm(144.0));
    CHECK(f.get(id).start_beat == 4.0);
    CHECK(f.get(id).length_beats == 8.0);
    CHECK(f.get(id).source_offset_beats == 0.0);
    CHECK(f.source(id, 2.0) == Approx(1.0)); // the same beat, the same audio
    CHECK(f.source(id, 8.0) == Approx(4.0)); // the whole take still fits the clip
    const ClipTimeline t(f.get(id), f.tempo());
    // one timeline second now reads 1.2 source seconds
    CHECK(t.source_at_timeline(t.start_seconds() + 1.0) == Approx(1.2));
    CHECK(t.timeline_at_source(1.2) == Approx(t.start_seconds() + 1.0));
    CHECK(ClipWarp(f.get(id), f.tempo(), 4.0).constant_ratio() == Approx(1.2));
    CHECK_FALSE(ClipWarp(f.get(id), f.tempo(), 4.0).identity());
    REQUIRE(f.bus.set_transport_bpm(120.0));
    CHECK(ClipWarp(f.get(id), f.tempo(), 4.0).identity());
}

TEST_CASE("source_tempo_from_project describes audio made across tempo changes", "[tempo-follow]") {
    // 120, a step to 90 at beat 6, a ramp from 100 at beat 10 to 160 at beat 18.
    const TempoMap project(120.0, {{6.0, 90.0, false}, {10.0, 100.0, true}, {18.0, 160.0, false}}, 4, 4, {});
    for (const double first_beat : {0.0, 2.5, 6.0, 11.7, 17.999, 25.0}) {
        INFO("first beat " << first_beat);
        const double zero = project.seconds_at(first_beat);
        const double seconds = 9.0;
        const SourceTempo made = source_tempo_from_project(project, zero, seconds);
        const TempoMap map = made.map();
        for (double s = 0.0; s <= seconds; s += 0.125) {
            // source beat x is timeline beat first_beat + x, s seconds after the first sample
            CHECK(map.beat_at_seconds(s) == Approx(project.beat_at_seconds(zero + s) - first_beat).margin(1e-5));
        }
        ClipModel clip;
        clip.kind = ClipKind::Audio;
        clip.start_beat = first_beat;
        clip.follow_tempo = true;
        clip.source_tempo = made;
        CHECK(ClipWarp(clip, project, seconds).identity()); // it plays exactly as recorded
        if (first_beat < 10.0) {
            clip.start_beat = first_beat + 8.0; // moved over other tempi: it has to be stretched
            CHECK_FALSE(ClipWarp(clip, project, seconds).identity());
        }
    }
}

TEST_CASE("A warp and its inverse agree across steps and ramps", "[tempo-follow]") {
    Fixture f;
    const auto id = f.recorded(2.0, 10.0);
    REQUIRE(f.bus.set_tempo_point(6.0, 90.0, false));
    REQUIRE(f.bus.set_tempo_point(12.0, 100.0, true));
    REQUIRE(f.bus.set_tempo_point(20.0, 180.0, false));
    const ClipWarp warp(f.get(id), f.tempo(), 10.0);
    CHECK(warp.constant_ratio() == 0.0);
    const TempoMap tempo = f.tempo();
    for (double s = 0.0; s <= 10.0; s += 0.2) {
        CHECK(warp.source_at_output(warp.output_at_source(s)) == Approx(s).margin(1e-9));
        // source beat 2 s lands on timeline beat 2 + 2 s
        CHECK(warp.output_at_source(s) ==
              Approx(tempo.seconds_at(2.0 + 2.0 * s) - tempo.seconds_at(2.0)).margin(1e-9));
    }
}

TEST_CASE("Following a clip of unknown tempo changes nothing until the tempo does", "[tempo-follow]") {
    Fixture f;
    const auto id = f.imported(3.0, 4.0, 4.0, 1.0); // trimmed: starts 0.5 s into the file
    const double before_start = f.source(id, 0.0);
    const double before_end = f.source(id, 4.0);
    CHECK(before_start == Approx(0.5));
    const auto undo = f.bus.undo_count();
    REQUIRE(f.apply(id, {.follow_tempo = true}) == 1);
    CHECK(f.bus.undo_count() == undo + 1);
    CHECK(f.get(id).follow_tempo);
    CHECK(f.get(id).source_tempo.bpm == Approx(120.0));
    CHECK(f.get(id).length_beats == 4.0);
    CHECK(f.source(id, 0.0) == Approx(before_start));
    CHECK(f.source(id, 4.0) == Approx(before_end));
    CHECK(ClipWarp(f.get(id), f.tempo(), 4.0).identity());
    REQUIRE(f.bus.set_transport_bpm(60.0));
    CHECK(f.source(id, 4.0) == Approx(before_end)); // now over twice the time
    REQUIRE(f.bus.undo());
    REQUIRE(f.bus.undo());
    CHECK_FALSE(f.get(id).follow_tempo);
    CHECK_FALSE(f.get(id).source_tempo.known());
    CHECK(f.get(id).source_offset_beats == 1.0);
}

TEST_CASE("Setting the source BPM by hand keeps the same audio and expresses it in beats", "[tempo-follow]") {
    Fixture f;
    const auto id = f.imported(0.0, 8.0, 4.0); // a 4 s file in a 120 project: 8 beats at its own speed
    REQUIRE(f.bus.set_clip_audio_params(f.track, id, 0.0F, 2.0, 1.0));
    // "this file is 90 BPM": 4 s are 6 beats
    REQUIRE(f.apply(id, {.follow_tempo = true, .source_bpm = 90.0}) == 1);
    CHECK(f.get(id).length_beats == Approx(6.0));
    CHECK(f.get(id).fade_in_beats == Approx(1.5));
    CHECK(f.get(id).fade_out_beats == Approx(0.75));
    CHECK(f.source(id, 6.0) == Approx(4.0));
    // correcting the tempo of a followed clip keeps the audio again
    REQUIRE(f.apply(id, {.source_bpm = 150.0}) == 1);
    CHECK(f.get(id).length_beats == Approx(10.0));
    CHECK(f.source(id, 10.0) == Approx(4.0));
    // back to the file's own speed: the same audio over 8 beats of the 120 project
    REQUIRE(f.apply(id, {.follow_tempo = false}) == 1);
    CHECK_FALSE(clip_follows_tempo(f.get(id)));
    CHECK(f.get(id).length_beats == Approx(8.0));
    CHECK(f.get(id).source_tempo.bpm == Approx(150.0)); // remembered
    CHECK(f.source(id, 8.0) == Approx(4.0));
    // storing a tempo does not by itself switch following on
    REQUIRE(f.apply(id, {.source_bpm = 100.0}) == 1);
    CHECK_FALSE(clip_follows_tempo(f.get(id)));
    CHECK(f.get(id).length_beats == Approx(8.0));
}

TEST_CASE("A user's 120 BPM recording made before D-022 follows after one change at 144", "[tempo-follow]") {
    Fixture f;
    const auto id = f.imported(8.0, 16.0, 8.0); // what an old project holds: natural, no tempo
    REQUIRE(f.bus.set_transport_bpm(144.0));    // the user already changed the tempo
    REQUIRE(f.apply(id, {.follow_tempo = true, .source_bpm = 120.0}) == 1);
    CHECK(f.get(id).start_beat == 8.0);
    // at 144 the old clip stopped after 6.67 s of the 8 s take; its 16 beats are the take's own
    CHECK(f.get(id).length_beats == 16.0);
    CHECK(f.source(id, 16.0) == Approx(8.0));
    CHECK(f.source(id, 2.0) == Approx(1.0));
}

TEST_CASE("A take trimmed at the front keeps its beats too, one trimmed at the end its audio", "[tempo-follow]") {
    Fixture f;
    const auto front = f.imported(8.0, 16.0, 8.0);
    REQUIRE(f.bus.trim_clip_start(f.track, front, 10.0)); // one second off the front, at 120
    const auto end = f.imported(32.0, 10.0, 8.0);        // only the first 5 s of the take
    REQUIRE(f.bus.set_transport_bpm(144.0));
    REQUIRE(f.apply(front, {.follow_tempo = true, .source_bpm = 120.0}) == 1);
    CHECK(f.get(front).length_beats == 14.0);
    CHECK(f.source(front, 0.0) == Approx(1.0));
    CHECK(f.source(front, 14.0) == Approx(8.0));
    // trimmed at the end there is no telling what the beats meant: what plays now is kept
    REQUIRE(f.apply(end, {.follow_tempo = true, .source_bpm = 120.0}) == 1);
    CHECK(f.get(end).length_beats == Approx(10.0 * 120.0 / 144.0));
}

TEST_CASE("Following at 120 before the tempo change keeps the whole clip", "[tempo-follow]") {
    Fixture f;
    const auto id = f.imported(8.0, 16.0, 8.0);
    REQUIRE(f.apply(id, {.follow_tempo = true}) == 1);
    REQUIRE(f.bus.set_transport_bpm(144.0));
    CHECK(f.get(id).length_beats == 16.0);
    CHECK(f.source(id, 16.0) == Approx(8.0));
}

TEST_CASE("Tempo changes apply to several clips in one undo step", "[tempo-follow]") {
    Fixture f;
    const auto a = f.imported(0.0, 4.0, 2.0);
    const auto b = f.imported(8.0, 4.0, 2.0);
    const auto midi_track = f.bus.create_track(TrackCategory::Instrument, "Keys");
    const auto midi = f.bus.create_midi_clip(midi_track, "notes", 0.0, 4.0);
    const auto undo = f.bus.undo_count();
    CHECK(f.bus.set_clips_tempo({{f.track, a, 0.0}, {f.track, b, 0.0}, {midi_track, midi, 0.0}},
                                {.follow_tempo = true, .preserve_pitch = false}) == 2);
    CHECK(f.bus.undo_count() == undo + 1);
    CHECK(f.get(a).follow_tempo);
    CHECK_FALSE(f.get(b).preserve_pitch);
    // nothing to change: no undo step
    CHECK(f.bus.set_clips_tempo({{f.track, a, 0.0}}, {.follow_tempo = true}) == 0);
    CHECK(f.bus.set_clips_tempo({{f.track, a, 0.0}}, {}) == 0);
    CHECK(f.bus.set_clips_tempo({{f.track, 999U, 0.0}}, {.follow_tempo = false}) == 0);
    CHECK(f.bus.undo_count() == undo + 1);
    REQUIRE(f.bus.undo());
    CHECK_FALSE(f.get(a).follow_tempo);
    CHECK_FALSE(f.get(b).follow_tempo);
    CHECK(f.get(b).preserve_pitch);
    REQUIRE(f.bus.redo());
    CHECK(f.get(b).follow_tempo);
}

TEST_CASE("Clips of frozen tracks keep their tempo settings", "[tempo-follow]") {
    Fixture f;
    const auto id = f.imported(0.0, 4.0, 2.0);
    ClipModel render = f.get(id);
    REQUIRE(f.bus.freeze_track(f.track, {render}));
    CHECK(f.apply(id, {.follow_tempo = true}) == 0);
    CHECK_FALSE(f.get(id).follow_tempo);
    // a tempo edit still goes through, and a trimmed clip under the freeze keeps its audio
    REQUIRE(f.bus.unfreeze_track(f.track));
    REQUIRE(f.bus.trim_clip_start(f.track, id, 1.0));
    REQUIRE(f.bus.freeze_track(f.track, {render}));
    const double before = ClipTimeline(f.get(id), f.tempo()).source_at_beat(1.0);
    REQUIRE(f.bus.set_transport_bpm(180.0));
    CHECK(ClipTimeline(f.get(id), f.tempo()).source_at_beat(1.0) == Approx(before));
}

TEST_CASE("A stretched clip follows with its source tempo and returns to its own speed", "[tempo-follow]") {
    Fixture f;
    // 4 s stretched to play 1.5x faster (an FLP import): 2.667 s, 5.33 beats at 120
    const auto id = f.imported(0.0, 4.0 / 1.5 * 2.0, 4.0, 0.0, 1.5);
    const auto source = f.get(id).unstretched_audio;
    REQUIRE(source != nullptr);
    REQUIRE(f.get(id).audio_buffer != source);
    REQUIRE(f.apply(id, {.follow_tempo = true}) == 1);
    CHECK(f.get(id).audio_buffer == source);
    CHECK(f.get(id).playback_rate == 1.0);
    CHECK(f.get(id).source_tempo.bpm == Approx(80.0)); // 120 / 1.5
    CHECK(f.get(id).length_beats == Approx(4.0 / 1.5 * 2.0));
    CHECK(ClipWarp(f.get(id), f.tempo(), 4.0).constant_ratio() == Approx(1.5)); // sounds as before
    CHECK(f.source(id, 2.0) == Approx(1.5));
    REQUIRE(f.apply(id, {.follow_tempo = false}) == 1);
    CHECK(f.get(id).playback_rate == 1.0);
    CHECK(f.get(id).length_beats == Approx(8.0)); // the whole file at its own speed
}

TEST_CASE("Keep natural speed also resets a stretched clip, pitch mode restretches it", "[tempo-follow]") {
    Fixture f;
    const auto id = f.imported(0.0, 4.0, 4.0, 0.0, 2.0);
    const auto source = f.get(id).unstretched_audio;
    REQUIRE(f.apply(id, {.preserve_pitch = false}) == 1);
    CHECK(f.get(id).audio_buffer == source); // varispeed reads the file
    REQUIRE(f.apply(id, {.preserve_pitch = true}) == 1);
    CHECK(f.get(id).audio_buffer->frame_count() == source->frame_count() / 2);
    REQUIRE(f.apply(id, {.follow_tempo = false}) == 1);
    CHECK(f.get(id).playback_rate == 1.0);
    CHECK(f.get(id).audio_buffer == source);
    CHECK(f.get(id).length_beats == Approx(8.0));
}

TEST_CASE("Split, trim, merge, duplicate and paste work on a followed clip at another tempo", "[tempo-follow]") {
    Fixture f;
    const auto id = f.recorded(4.0, 8.0); // 16 beats
    REQUIRE(f.bus.set_transport_bpm(150.0));
    REQUIRE(f.bus.set_tempo_point(10.0, 90.0));
    const auto right = f.bus.split_clip(f.track, id, 9.0);
    REQUIRE(right != 0);
    CHECK(f.get(right).source_offset_beats == Approx(5.0));
    CHECK(f.source(right, 0.0) == Approx(f.source(id, 5.0)));
    // the two halves share one rendering
    CHECK(ClipWarp(f.get(id), f.tempo(), 8.0).same_as(ClipWarp(f.get(right), f.tempo(), 8.0)));

    REQUIRE(f.bus.trim_clip_start(f.track, right, 12.0));
    CHECK(f.get(right).source_offset_beats == Approx(8.0));
    CHECK(f.source(right, 0.0) == Approx(4.0));
    CHECK(f.bus.merge_clips(f.track, {id, right}) == 0); // a gap: not a continuation any more
    REQUIRE(f.bus.trim_clip_start(f.track, right, 9.0));
    CHECK(f.source(right, 0.0) == Approx(2.5));
    REQUIRE(f.bus.merge_clips(f.track, {id, right}) == id);
    CHECK(f.get(id).length_beats == Approx(16.0));

    // the left edge cannot go before the first sample
    REQUIRE(f.bus.trim_clip_start(f.track, id, 6.0));
    REQUIRE(f.bus.trim_clip_start(f.track, id, 0.0));
    CHECK(f.get(id).start_beat == Approx(4.0));
    CHECK(f.get(id).source_offset_beats == Approx(0.0));

    const auto copies = f.bus.duplicate_clips({{f.track, id, 0.0}});
    REQUIRE(copies.size() == 1);
    CHECK(f.get(copies.front().clip_id).follow_tempo);
    CHECK(f.source(copies.front().clip_id, 4.0) == Approx(2.0));
    const auto pasted = f.bus.paste_clips({{f.track, f.get(id)}}, 64.0);
    REQUIRE(pasted.size() == 1);
    CHECK(f.source(pasted.front().clip_id, 4.0) == Approx(2.0));

    // a followed and a natural piece are not one clip
    const auto second = f.bus.split_clip(f.track, id, 8.0);
    REQUIRE(second != 0);
    REQUIRE(f.apply(second, {.follow_tempo = false}) == 1);
    CHECK(f.bus.merge_clips(f.track, {id, second}) == 0);
}

TEST_CASE("The pitch editor's clip mapping is exact for a followed clip", "[tempo-follow]") {
    Fixture f;
    const auto id = f.recorded(0.0, 8.0);
    REQUIRE(f.bus.set_transport_bpm(150.0));
    ClipTuneMap m = clip_tune_map(f.get(id), f.tempo());
    CHECK(m.rate == Approx(1.25));
    CHECK(m.buffer_scale == 1.0); // the analysis reads the source: nothing to redo on a tempo change
    CHECK(m.transpose_semitones == 0.0);
    CHECK(m.source_duration_s == Approx(8.0));
    CHECK(m.window_end() == Approx(8.0));
    CHECK(m.source_at_beat(f.tempo(), 4.0) == Approx(2.0));
    CHECK(m.beat_at_source(f.tempo(), 2.0) == Approx(4.0));

    REQUIRE(f.bus.set_tempo_point(8.0, 75.0));
    m = clip_tune_map(f.get(id), f.tempo());
    CHECK(m.source_at_beat(f.tempo(), 4.0) == Approx(2.0));
    CHECK(m.source_at_beat(f.tempo(), 12.0) == Approx(6.0));
    CHECK(m.beat_at_source(f.tempo(), 6.0) == Approx(12.0));

    REQUIRE(f.bus.delete_tempo_point(8.0));
    REQUIRE(f.apply(id, {.preserve_pitch = false}) == 1);
    m = clip_tune_map(f.get(id), f.tempo());
    CHECK(m.transpose_semitones == Approx(12.0 * std::log2(1.25)));
}

TEST_CASE("A tempo edit does not move the audio of a trimmed clip at natural speed", "[tempo-follow]") {
    Fixture f;
    const auto id = f.imported(4.0, 4.0, 8.0, 3.0); // starts 1.5 s into the file
    CHECK(f.source(id, 0.0) == Approx(1.5));
    REQUIRE(f.bus.set_transport_bpm(90.0, true));
    REQUIRE(f.bus.set_transport_bpm(150.0, true)); // a drag: one undo step
    f.bus.break_coalescing();
    CHECK(f.source(id, 0.0) == Approx(1.5));
    CHECK(f.get(id).start_beat == 4.0);
    CHECK(f.get(id).length_beats == 4.0); // beats unchanged, as before D-022
    REQUIRE(f.bus.undo());
    CHECK(f.get(id).source_offset_beats == 3.0);
    // a tempo change further along does not touch the offset
    REQUIRE(f.bus.set_tempo_point(2.0, 200.0));
    CHECK(f.get(id).source_offset_beats == 3.0);
    CHECK(f.source(id, 0.0) == Approx(1.5));
}

TEST_CASE("The project file keeps the tempo settings and leaves old clips as they were", "[tempo-follow]") {
    Fixture f;
    const auto legacy = f.imported(0.0, 4.0, 2.0);
    const std::string old_file = project_to_json_string(f.bus.model());
    CHECK(old_file.find("follow_tempo") == std::string::npos);
    CHECK(old_file.find("source_bpm") == std::string::npos);
    CHECK(old_file.find("preserve_pitch") == std::string::npos);
    {
        const auto loaded = project_from_json_string(old_file);
        REQUIRE(loaded.has_value());
        const ClipModel* c = loaded->find_clip(f.track, legacy);
        REQUIRE(c != nullptr);
        CHECK_FALSE(c->follow_tempo);
        CHECK_FALSE(c->source_tempo.known());
        CHECK(*loaded == f.bus.model());
    }

    const auto take = f.bus.create_audio_clip(
        f.track, "take", 8.0, 8.0, "", ramp_audio(4.0), 0.5, 1.0, false,
        SourceTempo{117.25, {{2.0, 90.0, true}, {6.0, 130.0, false}}}, true);
    const auto stored = f.imported(16.0, 4.0, 2.0);
    REQUIRE(f.apply(stored, {.source_bpm = 99.5}) == 1);
    const auto loaded = project_from_json_string(project_to_json_string(f.bus.model()));
    REQUIRE(loaded.has_value());
    const ClipModel* t = loaded->find_clip(f.track, take);
    REQUIRE(t != nullptr);
    CHECK(t->follow_tempo);
    CHECK_FALSE(t->preserve_pitch);
    CHECK(t->source_offset_beats == 0.5);
    CHECK(t->source_tempo == f.get(take).source_tempo);
    const ClipModel* s = loaded->find_clip(f.track, stored);
    REQUIRE(s != nullptr);
    CHECK_FALSE(s->follow_tempo);
    CHECK(s->source_tempo.bpm == 99.5);
    CHECK(*loaded == f.bus.model());
}

TEST_CASE("Broken tempo fields in a project file are ignored", "[tempo-follow]") {
    Fixture f;
    const auto id = f.imported(0.0, 4.0, 2.0);
    std::string text = project_to_json_string(f.bus.model());
    const auto at = text.find("\"audio_path\"");
    REQUIRE(at != std::string::npos);
    text.insert(at, "\"follow_tempo\": true, \"source_bpm\": \"fast\", \"source_tempo\": 3, ");
    const auto loaded = project_from_json_string(text);
    REQUIRE(loaded.has_value());
    const ClipModel* c = loaded->find_clip(f.track, id);
    REQUIRE(c != nullptr);
    CHECK_FALSE(c->follow_tempo); // nothing to follow with
    CHECK_FALSE(c->source_tempo.known());
}

TEST_CASE("Convert to mono keeps a followed clip following", "[tempo-follow]") {
    Fixture f;
    auto stereo = std::make_shared<AudioClipBuffer>();
    stereo->sample_rate = kSr;
    stereo->samples_l.assign(kSr, 0.5F);
    stereo->samples_r.assign(kSr, 0.1F);
    const auto id = f.bus.create_audio_clip(f.track, "take", 0.0, 2.0, "", stereo, 0.0, 1.0, true,
                                            SourceTempo{120.0, {}}, true);
    const auto dir = std::filesystem::temp_directory_path() / ("baccan-tempo-mono-" + std::to_string(::getpid()));
    std::filesystem::create_directories(dir);
    const MonoConversionResult done = convert_clips_to_mono(f.bus, {{f.track, id, 0.0}}, MonoSource::Mix, dir);
    CHECK(done.converted == 1);
    CHECK(f.get(id).follow_tempo);
    CHECK(f.get(id).source_tempo.bpm == 120.0);
    CHECK(f.get(id).audio_buffer == f.get(id).unstretched_audio);
    CHECK(f.get(id).audio_buffer->samples_l[100] == Approx(0.3F));
    CHECK(f.get(id).length_beats == 2.0);
    std::filesystem::remove_all(dir);
}

TEST_CASE("Harmony copies and track copies keep following", "[tempo-follow]") {
    Fixture f;
    const auto id = f.recorded(0.0, 2.0);
    const auto copy = f.bus.duplicate_track(f.track);
    REQUIRE(copy != 0);
    const ClipModel& c = f.bus.model().find_track(copy)->clips.front();
    CHECK(c.follow_tempo);
    CHECK(c.source_tempo == f.get(id).source_tempo);
}
