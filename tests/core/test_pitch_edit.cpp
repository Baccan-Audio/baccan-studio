// Baccan Tune stage 2: the pitch edit of audio clips in the project model - commands, undo / redo,
// save / load, clip split / trim / merge / duplicate and the clip <-> source time map.
#include "core/audio_stretch.hpp"
#include "core/command_bus.hpp"
#include "core/pitch_edit.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <cmath>
#include <filesystem>
#include <memory>

using namespace baccan::core;
namespace tune = baccan::tune;
using Catch::Approx;

namespace {

std::shared_ptr<AudioClipBuffer> buffer_of(double seconds, std::uint32_t rate = 8000) {
    auto b = std::make_shared<AudioClipBuffer>();
    b->sample_rate = rate;
    b->samples_l.assign(static_cast<std::size_t>(rate * seconds), 0.1F);
    b->samples_r = b->samples_l;
    return b;
}

/// Four notes of 0.75 s each, starting every second, in an 8 s recording.
std::shared_ptr<const tune::PitchEdit> seed(double duration = 8.0) {
    std::vector<tune::Note> notes;
    for (int i = 0; i < 4; ++i) {
        tune::Note n;
        n.start_s = 0.1 + i;
        n.end_s = 0.85 + i;
        n.pitch_midi = 60.0 + i * 2.0;
        notes.push_back(n);
    }
    return std::make_shared<const tune::PitchEdit>(tune::make_pitch_edit(notes, duration));
}

struct Fixture {
    CommandBus bus{make_empty_project()}; // 120 BPM
    std::uint32_t track = 0;
    std::uint32_t clip = 0;
    explicit Fixture(double rate = 1.0, bool preserve = true) {
        track = bus.create_track(TrackCategory::Audio, "Voice");
        // 8 beats = 4 s of timeline.
        clip = bus.create_audio_clip(track, "take", 4.0, 8.0, "", buffer_of(8.0), 0.0, rate, preserve);
    }
    const ClipModel& get(std::uint32_t id = 0) const { return *bus.model().find_clip(track, id == 0 ? clip : id); }
    std::shared_ptr<const tune::PitchEdit> edit(std::uint32_t id = 0) const { return get(id).pitch_edit; }
};

} // namespace

TEST_CASE("pitch edits are stored on the first change only", "[tune][commands]") {
    Fixture f;
    const auto s = seed();
    CHECK(f.edit() == nullptr);

    // Nothing to change: nothing is stored and no undo step is made.
    const std::size_t undo_before = f.bus.undo_count();
    CHECK_FALSE(f.bus.reset_pitch_notes(f.track, f.clip, {}));
    CHECK_FALSE(f.bus.correct_pitch(f.track, f.clip, s, {}, 0.0F));
    CHECK_FALSE(f.bus.set_pitch_scale(f.track, f.clip, s, tune::Scale{}));
    CHECK_FALSE(f.bus.update_pitch_notes(f.track, f.clip, s, {s->notes[0]}));
    CHECK_FALSE(f.bus.edit_pitch(f.track, f.clip, nullptr, "x", [](tune::PitchEdit&) { return true; }));
    CHECK(f.bus.undo_count() == undo_before);
    CHECK(f.edit() == nullptr);

    tune::EditNote n = s->notes[1];
    n.offset_cents = 100.0F;
    REQUIRE(f.bus.update_pitch_notes(f.track, f.clip, s, {n}));
    REQUIRE(f.edit() != nullptr);
    CHECK(f.edit()->notes.size() == 4);
    CHECK(f.edit()->find(2)->offset_cents == 100.0F);
    CHECK(s->notes[1].offset_cents == 0.0F); // the seed is untouched

    REQUIRE(f.bus.undo());
    CHECK(f.edit() == nullptr);
    REQUIRE(f.bus.redo());
    CHECK(f.edit()->find(2)->offset_cents == 100.0F);

    REQUIRE(f.bus.clear_pitch_edit(f.track, f.clip));
    CHECK(f.edit() == nullptr);
    CHECK_FALSE(f.bus.clear_pitch_edit(f.track, f.clip));
    REQUIRE(f.bus.undo());
    CHECK(f.edit() != nullptr);

    // Not an audio clip.
    const std::uint32_t inst = f.bus.model().tracks.front().track_id;
    const std::uint32_t midi = f.bus.create_midi_clip(inst, "m", 0.0, 4.0);
    CHECK_FALSE(f.bus.set_pitch_scale(inst, midi, s, {2, tune::ScaleType::Major}));
}

TEST_CASE("a drag coalesces into one undo step", "[tune][commands]") {
    Fixture f;
    const auto s = seed();
    const std::size_t start = f.bus.undo_count();
    tune::EditNote n = s->notes[0];
    for (int i = 1; i <= 10; ++i) {
        n.offset_cents = static_cast<float>(i * 10);
        REQUIRE(f.bus.update_pitch_notes(f.track, f.clip, s, {n}, true));
    }
    CHECK(f.bus.undo_count() == start + 1);
    f.bus.break_coalescing();
    n.offset_cents = 200.0F;
    REQUIRE(f.bus.update_pitch_notes(f.track, f.clip, s, {n}, true));
    CHECK(f.bus.undo_count() == start + 2);

    // A slider on the same clip is its own step.
    REQUIRE(f.bus.correct_pitch(f.track, f.clip, s, {}, 0.3F, std::nullopt, std::nullopt, true));
    REQUIRE(f.bus.correct_pitch(f.track, f.clip, s, {}, 0.6F, std::nullopt, std::nullopt, true));
    CHECK(f.bus.undo_count() == start + 3);

    REQUIRE(f.bus.undo());
    REQUIRE(f.bus.undo());
    CHECK(f.edit()->find(1)->offset_cents == 100.0F);
    REQUIRE(f.bus.undo());
    CHECK(f.edit() == nullptr);
}

TEST_CASE("split, merge, correct, scale and reset commands", "[tune][commands]") {
    Fixture f;
    const auto s = seed();
    const auto right = f.bus.split_pitch_note(f.track, f.clip, s, 2, 1.5);
    REQUIRE(right == 5);
    CHECK(f.edit()->notes.size() == 5);
    CHECK(f.bus.split_pitch_note(f.track, f.clip, s, 2, 3.0) == 0);
    CHECK(f.bus.merge_pitch_notes(f.track, f.clip, s, {2, 3}) == 0); // 5 sits between them
    REQUIRE(f.bus.merge_pitch_notes(f.track, f.clip, s, {2, 5}) == 2);
    CHECK(f.edit()->notes.size() == 4);
    REQUIRE(f.bus.undo());
    CHECK(f.edit()->notes.size() == 5);

    REQUIRE(f.bus.correct_pitch(f.track, f.clip, s, {1}, 1.0F, 0.5F, tune::Scale{2, tune::ScaleType::Major}));
    CHECK(f.edit()->scale == tune::Scale{2, tune::ScaleType::Major});
    CHECK(f.edit()->find(1)->correction == 1.0F);
    CHECK(f.edit()->find(1)->drift_scale == 0.5F);
    CHECK(tune::target_midi(*f.edit()->find(1), f.edit()->scale) == Approx(59.0)); // C -> B in D major

    REQUIRE(f.bus.reset_pitch_notes(f.track, f.clip, {1}));
    CHECK(f.edit()->find(1)->is_unedited());
}

TEST_CASE("frozen tracks refuse pitch edits", "[tune][commands]") {
    Fixture f;
    ClipModel frozen = f.get();
    frozen.clip_id = 900;
    REQUIRE(f.bus.freeze_track(f.track, {frozen}));
    CHECK_FALSE(f.bus.set_pitch_scale(f.track, f.clip, seed(), {2, tune::ScaleType::Major}));
    CHECK(f.edit() == nullptr);
}

TEST_CASE("pitch edits survive save and load; projects without them are unchanged", "[tune][io]") {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "baccan_tune_io_test";
    fs::create_directories(dir);
    const fs::path wav = dir / "take.wav";
    const auto buf = buffer_of(8.0);
    REQUIRE(write_wav_file(wav, buf->samples_l.data(), buf->samples_r.data(), buf->frame_count(), buf->sample_rate));

    CommandBus bus(make_empty_project());
    const auto track = bus.create_track(TrackCategory::Audio, "Voice");
    const auto clip = bus.create_audio_clip(track, "take", 4.0, 8.0, wav.string(), buf);

    // No edit: the file has no trace of Tune (byte for byte the old format).
    const std::string plain = project_to_json_string(bus.model());
    CHECK(plain.find("pitch_edit") == std::string::npos);
    const auto reloaded = project_from_json_string(plain, dir);
    REQUIRE(reloaded.has_value());
    CHECK(reloaded->find_clip(track, clip)->pitch_edit == nullptr);
    CHECK(project_to_json_string(*reloaded) == plain);

    const auto s = seed();
    tune::EditNote moved = s->notes[2];
    moved.start_s += 0.05;
    moved.end_s += 0.1;
    moved.offset_cents = -33.5F;
    moved.correction = 0.7F;
    moved.drift_scale = 0.0F;
    moved.vibrato_scale = 1.5F;
    moved.formant_cents = 250.0F;
    moved.gain_db = -4.5F;
    REQUIRE(bus.update_pitch_notes(track, clip, s, {moved}));
    REQUIRE(bus.set_pitch_scale(track, clip, s, {9, tune::ScaleType::MinorPentatonic}));
    REQUIRE(bus.split_pitch_note(track, clip, s, 4, 3.5) != 0);

    const std::string text = project_to_json_string(bus.model());
    const auto back = project_from_json_string(text, dir);
    REQUIRE(back.has_value());
    const ClipModel* c = back->find_clip(track, clip);
    REQUIRE(c != nullptr);
    REQUIRE(c->pitch_edit != nullptr);
    CHECK(*c->pitch_edit == *bus.model().find_clip(track, clip)->pitch_edit);
    CHECK(*c == *bus.model().find_clip(track, clip));
    CHECK(project_to_json_string(*back) == text);

    // A project file saved to disk (and as a container) keeps it too.
    for (const char* name : {"p.baccan.json", "p.baccan"}) {
        REQUIRE(save_project_file(bus.model(), dir / name));
        const auto loaded = load_project_file(dir / name);
        REQUIRE(loaded.has_value());
        REQUIRE(loaded->find_clip(track, clip)->pitch_edit != nullptr);
        CHECK(*loaded->find_clip(track, clip)->pitch_edit == *c->pitch_edit);
    }

    // Damaged data never stops the project from loading.
    auto j = nlohmann::json::parse(text);
    auto& pe = j["tracks"].back()["clips"][0]["pitch_edit"];
    REQUIRE(pe.is_object());
    pe["scale"] = 7;
    pe["key"] = "x";
    pe["notes"][0]["pitch"] = "high";
    pe["notes"][1] = 3;
    pe["notes"][2]["offset_cents"] = 1e300;
    const auto damaged = project_from_json_string(j.dump(), dir);
    REQUIRE(damaged.has_value());
    const auto& e = damaged->find_clip(track, clip)->pitch_edit;
    REQUIRE(e != nullptr);
    CHECK(e->notes.size() == 4);
    CHECK(e->scale == tune::Scale{});
    fs::remove_all(dir);
}

TEST_CASE("the clip time map matches what the engine plays", "[tune][time]") {
    const TempoMap map(120.0);
    SECTION("original speed, trimmed") {
        Fixture f;
        REQUIRE(f.bus.trim_clip_start(f.track, f.clip, 6.0)); // 1 s into the source
        const ClipTuneMap m = clip_tune_map(f.get(), map);
        CHECK(m.clip_start_s == Approx(3.0));
        CHECK(m.rate == 1.0);
        CHECK(m.offset_s == Approx(1.0));
        CHECK(m.source_duration_s == Approx(8.0));
        CHECK(m.window_start() == Approx(1.0));
        CHECK(m.window_end() == Approx(4.0));
        CHECK(m.source_at_beat(map, 8.0) == Approx(2.0));
        CHECK(m.beat_at_source(map, 2.0) == Approx(8.0));
        CHECK(m.transpose_semitones == 0.0);
    }
    for (const bool preserve : {true, false}) {
        INFO("preserve pitch " << preserve);
        Fixture f(2.0, preserve);
        REQUIRE(f.bus.trim_clip_start(f.track, f.clip, 5.0)); // 0.5 s of timeline = 1 s of source
        const ClipTuneMap m = clip_tune_map(f.get(), map);
        CHECK(m.rate == 2.0);
        CHECK(m.offset_s == Approx(1.0));
        CHECK(m.source_duration_s == Approx(8.0).margin(0.001));
        CHECK(m.window_end() == Approx(8.0).margin(0.001));
        CHECK(m.source_at_timeline(m.clip_start_s + 1.0) == Approx(3.0));
        CHECK(m.buffer_scale == (preserve ? 2.0 : 1.0));
        CHECK(m.transpose_semitones == Approx(preserve ? 0.0 : 12.0));
        // The engine reads buffer second (t * read_rate + offset); in source seconds that is the same.
        const ClipReadParams rp = clip_read_params(f.get());
        const double buffer_s = 1.0 * rp.read_rate + rp.offset_beats_in_buffer * 60.0 / map.base_bpm();
        CHECK(buffer_s * m.buffer_scale == Approx(m.source_at_timeline(m.clip_start_s + 1.0)));
    }
}

TEST_CASE("clip split, duplicate, paste, trim and merge carry the pitch edit", "[tune][clips]") {
    Fixture f;
    const auto s = seed();
    tune::EditNote n = s->notes[0];
    n.offset_cents = 50.0F;
    REQUIRE(f.bus.update_pitch_notes(f.track, f.clip, s, {n}));
    const auto original = f.edit();

    // Trimming keeps every note: notes are anchored to the audio.
    REQUIRE(f.bus.trim_clip_start(f.track, f.clip, 6.0));
    CHECK(*f.edit() == *original);
    REQUIRE(f.bus.trim_clip_start(f.track, f.clip, 4.0));
    CHECK(*f.edit() == *original);

    const auto right = f.bus.split_clip(f.track, f.clip, 7.0); // 1.5 s: inside note 2
    REQUIRE(right != 0);
    CHECK(f.edit() == f.edit(right)); // shared, immutable

    const auto copies = f.bus.duplicate_clips({{f.track, f.clip, 0.0}}, 32.0);
    REQUIRE(copies.size() == 1);
    CHECK(f.edit(copies[0].clip_id) == original);
    const auto pasted = f.bus.paste_clips({{f.track, f.get()}}, 64.0);
    REQUIRE(pasted.size() == 1);
    CHECK(*f.edit(pasted[0].clip_id) == *original);
    const auto dup_track = f.bus.duplicate_track(f.track);
    REQUIRE(dup_track != 0);
    CHECK(*f.bus.model().find_track(dup_track)->clips.front().pitch_edit == *original);

    // Editing one half leaves the other alone ...
    REQUIRE(f.bus.reset_pitch_notes(f.track, f.clip, {1}));
    tune::EditNote r2 = f.edit(right)->notes[2];
    r2.offset_cents = -200.0F;
    REQUIRE(f.bus.update_pitch_notes(f.track, right, nullptr, {r2}));
    CHECK(f.edit()->find(1)->offset_cents == 0.0F);
    CHECK(f.edit()->find(r2.id)->offset_cents == 0.0F);
    CHECK(f.edit(right)->find(1)->offset_cents == 50.0F);

    // ... and merging keeps what each half plays.
    REQUIRE(f.bus.merge_clips(f.track, {f.clip, right}) == f.clip);
    REQUIRE(f.edit() != nullptr);
    CHECK(f.edit()->find(1)->offset_cents == 0.0F);          // the left half plays note 1
    CHECK(f.edit()->find(r2.id)->offset_cents == -200.0F);   // the right half plays note 3
    REQUIRE(f.bus.undo());
    CHECK(f.edit(right)->find(r2.id)->offset_cents == -200.0F);
}

TEST_CASE("merging an untouched split restores the clip exactly", "[tune][clips]") {
    Fixture f;
    const auto s = seed();
    REQUIRE(f.bus.set_pitch_scale(f.track, f.clip, s, {5, tune::ScaleType::Dorian}));
    const ClipModel before = f.get();
    const auto right = f.bus.split_clip(f.track, f.clip, 7.0);
    REQUIRE(right != 0);
    REQUIRE(f.bus.merge_track_clips(f.track) == 1);
    CHECK(f.get() == before);

    // Split first, edit one half only: the merged clip holds that edit in its window.
    Fixture g;
    const auto half = g.bus.split_clip(g.track, g.clip, 7.0);
    tune::EditNote n = s->notes[2]; // 2.1 .. 2.85 s, in the right half
    n.offset_cents = 100.0F;
    REQUIRE(g.bus.update_pitch_notes(g.track, half, s, {n}));
    REQUIRE(g.bus.merge_clips(g.track, {g.clip, half}) == g.clip);
    REQUIRE(g.edit() != nullptr);
    CHECK(g.edit()->notes.size() == 4);
    CHECK(g.edit()->find(3)->offset_cents == 100.0F);
}

namespace {

/// A contour for `seed()`: the four notes are voiced at -20 dB; between notes 1 and 2 (0.9 .. 1.05 s)
/// a spoken word, audible but with no pitch; silence elsewhere.
tune::PitchContour seed_contour(double duration = 8.0) {
    tune::PitchContour c;
    c.hop_s = 0.005;
    c.frames.resize(static_cast<std::size_t>(duration / c.hop_s));
    for (std::size_t i = 0; i < c.frames.size(); ++i) {
        tune::PitchFrame& f = c.frames[i];
        f.time_s = static_cast<double>(i) * c.hop_s;
        const double t = f.time_s;
        for (int k = 0; k < 4; ++k) {
            if (t >= 0.1 + k && t < 0.85 + k) {
                f.voiced = true;
                f.midi = static_cast<float>(60.0 + k * 2.0);
                f.hz = static_cast<float>(440.0 * std::exp2((f.midi - 69.0) / 12.0));
                f.rms_db = -20.0F;
            }
        }
        if (t >= 0.9 && t < 1.05) {
            f.rms_db = -26.0F;
        }
    }
    return c;
}

} // namespace

TEST_CASE("unpitched blocks: stored on first touch, moved in one undo step, saved and loaded", "[tune][commands][io]") {
    Fixture f;
    const auto s = seed();
    const tune::PitchContour contour = seed_contour();
    const auto found = tune::unpitched_blocks(contour, *s);
    REQUIRE(found.size() == 1);
    CHECK(found[0].source_start_s == Approx(0.9).margin(0.02));
    CHECK_FALSE(found[0].stored);

    // Clicking the found word and dragging it 30 ms earlier: one undo step, no note touched.
    const std::size_t start = f.bus.undo_count();
    const std::uint32_t id =
        f.bus.store_unpitched_block(f.track, f.clip, s, contour, 0.95, CommandBus::PitchGesture::Notes);
    REQUIRE(id != 0);
    for (int i = 1; i <= 3; ++i) {
        tune::EditNote moved = *f.edit()->find(id);
        const double d = found[0].start_s - 0.01 * i - moved.start_s;
        moved.start_s += d;
        moved.end_s += d;
        REQUIRE(f.bus.update_pitch_notes(f.track, f.clip, s, {moved}, true));
    }
    f.bus.break_coalescing();
    CHECK(f.bus.undo_count() == start + 1);
    CHECK(f.edit()->find(id)->start_s == Approx(found[0].start_s - 0.03));
    CHECK(f.edit()->find(id)->source_start_s == Approx(found[0].source_start_s));
    for (const tune::EditNote& n : s->notes) {
        CHECK(*f.edit()->find(n.id) == n);
    }
    CHECK(f.bus.model().find_track(f.track)->clips.size() == 1); // the clip was not split
    REQUIRE(f.bus.undo());
    CHECK(f.edit() == nullptr);
    REQUIRE(f.bus.redo());

    // Its pitch cannot be set through the bus either.
    tune::EditNote pitched = *f.edit()->find(id);
    pitched.offset_cents = 300.0F;
    pitched.correction = 1.0F;
    (void)f.bus.update_pitch_notes(f.track, f.clip, s, {pitched});
    CHECK(f.edit()->find(id)->offset_cents == 0.0F);
    CHECK(f.edit()->find(id)->correction == 0.0F);

    // Save and load keep the block; a Normal detection is not written.
    const std::string text = project_to_json_string(f.bus.model());
    CHECK(text.find("\"unpitched\"") != std::string::npos);
    CHECK(text.find("\"detection\"") == std::string::npos);
    const auto back = project_from_json_string(text, {});
    REQUIRE(back.has_value());
    REQUIRE(back->find_clip(f.track, f.clip)->pitch_edit != nullptr);
    CHECK(*back->find_clip(f.track, f.clip)->pitch_edit == *f.edit());

    // Clip split and merge keep it.
    const auto right = f.bus.split_clip(f.track, f.clip, 6.0);
    REQUIRE(right != 0);
    CHECK(f.edit(right)->find(id)->unpitched);
    REQUIRE(f.bus.merge_clips(f.track, {f.clip, right}) == f.clip);
    REQUIRE(f.edit()->find(id) != nullptr);
    CHECK(f.edit()->find(id)->unpitched);
    CHECK(f.edit()->find(id)->start_s == Approx(found[0].start_s - 0.03));
}

TEST_CASE("note boundaries, added notes and detection settings are commands", "[tune][commands][io]") {
    Fixture f;
    const auto s = seed();
    const tune::PitchContour contour = seed_contour();

    // A boundary drag is one undo step and moves no audio.
    const std::size_t start = f.bus.undo_count();
    for (double t : {0.98, 0.95, 0.92}) {
        REQUIRE(f.bus.set_pitch_note_boundary(f.track, f.clip, s, 2, tune::NoteEdge::Start, t, &contour, true));
    }
    f.bus.break_coalescing();
    CHECK(f.bus.undo_count() == start + 1);
    const tune::EditNote& n2 = *f.edit()->find(2);
    CHECK(n2.start_s == Approx(0.92));
    CHECK(n2.source_start_s == Approx(0.92));
    CHECK(n2.end_s == s->notes[1].end_s);
    CHECK(tune::unpitched_blocks(contour, *f.edit()).size() <= 1);
    REQUIRE(f.bus.undo());

    // "Add note" over the word: no pitch there, so an unpitched block that says so.
    const tune::AddNoteResult added = f.bus.add_pitch_note(f.track, f.clip, s, contour, 0.9, 1.05, 70.0);
    REQUIRE(added.id != 0);
    CHECK_FALSE(added.pitched);
    CHECK_FALSE(added.message.empty());
    std::string why;
    CHECK_FALSE(f.bus.convert_unpitched_block(f.track, f.clip, s, contour, added.id, 70.0, &why));
    CHECK_FALSE(why.empty());
    REQUIRE(f.bus.undo());
    CHECK(f.edit() == nullptr);

    // Detection settings: one undo step, saved with every value, old files open as Normal.
    tune::PitchEdit sensitive = *s;
    sensitive.detection = tune::detection_preset(tune::DetectionPreset::Sensitive);
    REQUIRE(f.bus.set_pitch_detection(f.track, f.clip, std::make_shared<const tune::PitchEdit>(sensitive)));
    CHECK(f.edit()->detection == sensitive.detection);
    const std::string text = project_to_json_string(f.bus.model());
    auto j = nlohmann::json::parse(text);
    const auto& det = j["tracks"].back()["clips"][0]["pitch_edit"]["detection"];
    REQUIRE(det.is_object());
    CHECK(det["preset"] == "sensitive");
    CHECK(det["unvoiced_bias"].get<double>() == Approx(sensitive.detection.unvoiced_bias));
    CHECK(det.size() == 1 + tune::kDetectionFieldCount);
    const auto back = project_from_json_string(text, {});
    REQUIRE(back.has_value());
    CHECK(back->find_clip(f.track, f.clip)->pitch_edit->detection == sensitive.detection);
    // A file whose preset name later means other values keeps its own values.
    j["tracks"].back()["clips"][0]["pitch_edit"]["detection"]["min_note_seconds"] = 0.045;
    const auto custom = project_from_json_string(j.dump(), {});
    REQUIRE(custom.has_value());
    CHECK(custom->find_clip(f.track, f.clip)->pitch_edit->detection.min_note_seconds == Approx(0.045));
    CHECK(custom->find_clip(f.track, f.clip)->pitch_edit->detection.unvoiced_bias ==
          Approx(sensitive.detection.unvoiced_bias));
    // Without "detection" (every project saved before it existed): Normal.
    j["tracks"].back()["clips"][0]["pitch_edit"].erase("detection");
    const auto old = project_from_json_string(j.dump(), {});
    REQUIRE(old.has_value());
    CHECK(old->find_clip(f.track, f.clip)->pitch_edit->detection.is_default());
    REQUIRE(f.bus.undo());
    CHECK(f.edit() == nullptr);
}
