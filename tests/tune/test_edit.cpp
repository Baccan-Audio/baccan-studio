#include "tune/analysis.hpp"
#include "tune/edit.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <numbers>
#include <vector>

using namespace baccan::tune;
using Catch::Approx;

namespace {

constexpr double kHop = 0.005;

/// A synthetic contour: three notes (C4 0.5-1.5 s, E4 1.5-2.5 s, G4 3.0-4.0 s) in a 5 s recording.
/// The G4 has a 5 Hz, 40 cent vibrato and a rising drift of 60 cents.
PitchContour contour() {
    PitchContour c;
    c.hop_s = kHop;
    c.frames.resize(1000);
    for (std::size_t i = 0; i < c.frames.size(); ++i) {
        const double t = static_cast<double>(i) * kHop;
        PitchFrame& f = c.frames[i];
        f.time_s = t;
        double midi = 0.0;
        if (t >= 0.5 && t < 1.5) {
            midi = 60.0;
        } else if (t >= 1.5 && t < 2.5) {
            midi = 64.0;
        } else if (t >= 3.0 && t < 4.0) {
            midi = 67.0 + 0.6 * (t - 3.5) + 0.4 * std::sin(2.0 * std::numbers::pi * 5.0 * (t - 3.0));
        }
        f.voiced = midi > 0.0;
        f.midi = static_cast<float>(midi);
    }
    return c;
}

Note note_at(double start_s, double end_s, double midi) {
    Note n;
    n.start_s = start_s;
    n.end_s = end_s;
    n.pitch_midi = midi;
    return n;
}

std::vector<Note> notes() {
    std::vector<Note> out{note_at(0.5, 1.5, 60.0), note_at(1.5, 2.5, 64.0), note_at(3.0, 4.0, 67.0)};
    out[2].has_vibrato = true;
    out[2].vibrato_rate_hz = 5.0F;
    out[2].vibrato_depth_cents = 40.0F;
    return out;
}

PitchEdit edit() {
    return make_pitch_edit(notes(), 5.0);
}

} // namespace

TEST_CASE("scales: membership, nearest and stepping", "[tune][edit]") {
    const Scale c_major{0, ScaleType::Major};
    CHECK(c_major.contains(60));
    CHECK_FALSE(c_major.contains(61));
    CHECK(c_major.nearest(60.4) == 60);
    CHECK(c_major.nearest(61.0) == 60); // tie goes down
    CHECK(c_major.nearest(61.2) == 62);
    CHECK(c_major.step(60.0, 2) == 64);
    CHECK(c_major.step(60.0, -1) == 59);
    CHECK(c_major.step(60.0, 7) == 72);
    CHECK(c_major.degrees_between(60.0, 67.0) == 4);
    CHECK(c_major.degrees_between(67.0, 60.0) == -4);

    const Scale a_minor{9, ScaleType::NaturalMinor};
    CHECK(a_minor.mask() == c_major.mask());
    const Scale chromatic{};
    CHECK(chromatic.nearest(61.4) == 61);
    CHECK(chromatic.step(61.0, 3) == 64);
    for (int t = 0; t < kScaleTypeCount; ++t) {
        const auto type = static_cast<ScaleType>(t);
        CHECK(parse_scale_type(scale_type_slug(type)) == type);
        CHECK(parse_scale_type(scale_type_name(type)) == type);
        CHECK(Scale{7, type}.contains(7));
    }
    CHECK(parse_scale_type("minor") == ScaleType::NaturalMinor);
    CHECK_FALSE(parse_scale_type("bogus").has_value());
}

TEST_CASE("note names parse and print", "[tune][edit]") {
    CHECK(note_name(60.0) == "C4");
    CHECK(note_name(69.12, true) == "A4 +12");
    CHECK(note_name(58.8, true) == "B3 -20");
    CHECK(note_name(59.0) == "B3");
    CHECK(parse_note_name("C4").value() == Approx(60.0));
    CHECK(parse_note_name("a4").value() == Approx(69.0));
    CHECK(parse_note_name("Bb2").value() == Approx(46.0));
    CHECK(parse_note_name("C#3 +25c").value() == Approx(49.25));
    CHECK(parse_note_name("A4 -10").value() == Approx(68.9));
    CHECK(parse_note_name("69.5").value() == Approx(69.5));
    CHECK(parse_note_name("C-1").value() == Approx(0.0));
    CHECK_FALSE(parse_note_name("H4").has_value());
    CHECK_FALSE(parse_note_name("A").has_value());
    CHECK_FALSE(parse_note_name("A99").has_value());
    CHECK_FALSE(parse_note_name("").has_value());
    CHECK(parse_pitch_class("Db") == 1);
    CHECK(parse_pitch_class("cb") == 11);
    CHECK_FALSE(parse_pitch_class("C4").has_value());
}

TEST_CASE("pitch edit from analysis is the identity", "[tune][edit]") {
    const PitchEdit e = edit();
    REQUIRE(e.notes.size() == 3);
    CHECK(e.notes[0].id == 1);
    CHECK(e.notes[2].id == 3);
    CHECK(e.next_note_id == 4);
    CHECK(e.is_identity());
    CHECK(e.notes[2].vibrato_rate_hz == 5.0F);

    // Every frame of the identity edit stays where it was.
    const auto frames = edit_frames(contour(), e);
    for (const EditFrame& f : frames) {
        CHECK(f.shift_semitones == 0.0F);
        CHECK(f.output_s == Approx(f.source_s));
    }
    CHECK_FALSE(dirty_range(e, e).has_value());

    // A time-stretched analysis buffer: times are scaled back to source seconds.
    const PitchEdit stretched = make_pitch_edit(notes(), 10.0, 2.0);
    CHECK(stretched.notes[1].start_s == Approx(3.0));
    CHECK(stretched.notes[1].end_s == Approx(5.0));
    CHECK(stretched.notes[2].vibrato_rate_hz == Approx(2.5F));
}

TEST_CASE("target pitch: offset, correction and varispeed transpose", "[tune][edit]") {
    PitchEdit e = edit();
    EditNote& n = e.notes[0];
    n.detected_midi = 60.3;
    CHECK(target_midi(n, e.scale) == Approx(60.3));
    n.offset_cents = 100.0F;
    CHECK(target_midi(n, e.scale) == Approx(61.3));
    n.correction = 0.5F;
    CHECK(target_midi(n, e.scale) == Approx(61.15));
    n.correction = 1.0F;
    CHECK(target_midi(n, e.scale) == Approx(61.0));
    e.scale = {0, ScaleType::Major};
    CHECK(target_midi(n, e.scale) == Approx(62.0));
    // Heard pitch is 0.5 semitone higher (varispeed): the correction snaps what is heard.
    n.offset_cents = 0.0F;
    CHECK(target_midi(n, e.scale, 0.5) + 0.5 == Approx(60.0));
    set_target_midi(n, 64.0);
    CHECK(n.correction == 0.0F);
    CHECK(target_midi(n, e.scale) == Approx(64.0));
}

TEST_CASE("pitch drag snaps to semitones and scale degrees", "[tune][edit]") {
    PitchEdit e = edit();
    e.notes[0].detected_midi = 60.2;
    e.notes[1].detected_midi = 63.9;
    const std::vector<EditNote> originals{e.notes[0], e.notes[1]};
    const Scale major{0, ScaleType::Major};

    // No movement, no change (also no snapping on a click).
    CHECK(drag_pitch(originals, 1, 0.0, SnapMode::Semitone, e.scale) == originals);

    auto free = drag_pitch(originals, 1, 1.5, SnapMode::Off, e.scale);
    CHECK(target_midi(free[0], e.scale) == Approx(61.7));
    CHECK(target_midi(free[1], e.scale) == Approx(65.4));

    auto semi = drag_pitch(originals, 1, 1.9, SnapMode::Semitone, e.scale);
    CHECK(target_midi(semi[0], e.scale) == Approx(62.0));
    CHECK(target_midi(semi[1], e.scale) == Approx(66.0));

    // Scale snap: the anchor C4 -> E4 is two degrees, the E4 follows to G4.
    auto in_scale = drag_pitch(originals, 1, 3.6, SnapMode::Scale, major);
    CHECK(target_midi(in_scale[0], major) == Approx(64.0));
    CHECK(target_midi(in_scale[1], major) == Approx(67.0));

    // Under varispeed the heard pitch lands on the semitone.
    auto vari = drag_pitch(originals, 1, 1.0, SnapMode::Semitone, e.scale, 0.4);
    CHECK(target_midi(vari[0], e.scale) + 0.4 == Approx(62.0));
}

TEST_CASE("time edits stay ordered and inside the recording", "[tune][edit]") {
    PitchEdit e = edit();
    // Notes 1 and 2 touch at 1.5 s: moving that edge moves both.
    REQUIRE(set_note_start(e, 2, 1.7));
    CHECK(e.notes[0].end_s == Approx(1.7));
    CHECK(e.notes[1].start_s == Approx(1.7));
    CHECK(e.notes[0].source_end_s == Approx(1.5));
    REQUIRE(set_note_end(e, 1, 0.0));
    CHECK(e.notes[0].end_s == Approx(0.5 + kMinNoteSeconds));
    CHECK(e.notes[1].start_s == Approx(0.5 + kMinNoteSeconds));
    // A free edge stops at the neighbour.
    REQUIRE(set_note_end(e, 2, 3.7));
    CHECK(e.notes[1].end_s == Approx(3.0));
    CHECK(e.notes[2].start_s == Approx(3.0)); // now touching
    REQUIRE(set_note_end(e, 3, 99.0));
    CHECK(e.notes[2].end_s == Approx(5.0));
    CHECK_FALSE(set_note_end(e, 77, 1.0));

    e = edit();
    REQUIRE(move_notes(e, {3}, -10.0));
    CHECK(e.notes[2].start_s == Approx(2.5));
    CHECK(e.notes[2].duration_s() == Approx(1.0));
    REQUIRE(move_notes(e, {1, 2}, -10.0));
    CHECK(e.notes[0].start_s == Approx(0.0));
    CHECK(e.notes[1].start_s == Approx(1.0));
    REQUIRE(move_notes(e, {3}, 10.0));
    CHECK(e.notes[2].end_s == Approx(5.0));
    CHECK_FALSE(move_notes(e, {3}, 1.0));
    CHECK_FALSE(move_notes(e, {}, 1.0));
}

TEST_CASE("split and merge keep the sound and are inverse", "[tune][edit]") {
    const PitchContour c = contour();
    PitchEdit e = edit();
    e.notes[2].offset_cents = 100.0F;
    const PitchEdit before = e;
    const auto before_frames = edit_frames(c, e);

    const std::uint32_t right = split_note(e, 3, 3.5, &c);
    REQUIRE(right == 4);
    REQUIRE(e.notes.size() == 4);
    CHECK(e.notes[2].end_s == Approx(3.5));
    CHECK(e.notes[3].source_start_s == Approx(3.5));
    CHECK(e.notes[2].detected_midi < 67.0); // the drift gives each half its own centre
    CHECK(e.notes[3].detected_midi > 67.0);
    CHECK(e.notes[3].offset_cents == 100.0F);

    // Same audio: every voiced frame ends at the same pitch (offset only, so the shift is constant).
    const auto after_frames = edit_frames(c, e);
    for (std::size_t i = 600; i < 800; ++i) {
        CHECK(after_frames[i].shift_semitones == Approx(before_frames[i].shift_semitones).margin(1e-4));
    }

    CHECK(split_note(e, 3, 3.001, &c) == 0);
    CHECK(split_note(e, 99, 3.2, &c) == 0);
    CHECK(merge_notes(e, {1, 4}, &c) == 0); // not neighbours
    CHECK(merge_notes(e, {3}, &c) == 0);
    REQUIRE(merge_notes(e, {4, 3}, &c) == 3);
    REQUIRE(e.notes.size() == 3);
    CHECK(e.notes[2].detected_midi == Approx(before.notes[2].detected_midi).margin(0.05));
    CHECK(e.notes[2].offset_cents == 100.0F);
    CHECK(e.notes[2].source_end_s == Approx(4.0));
    CHECK(e.notes[2].end_s == Approx(4.0));
}

TEST_CASE("split of a moved note cuts source and output in proportion", "[tune][edit]") {
    PitchEdit e = edit();
    REQUIRE(set_note_end(e, 3, 4.5)); // stretched 1.0 -> 1.5 s
    const std::uint32_t right = split_note(e, 3, 3.75);
    REQUIRE(right != 0);
    CHECK(e.notes[2].source_end_s == Approx(3.5));
    CHECK(e.notes[3].source_start_s == Approx(3.5));
    CHECK(e.notes[3].end_s == Approx(4.5));
}

TEST_CASE("correct and reset", "[tune][edit]") {
    PitchEdit e = edit();
    REQUIRE(correct_notes(e, {1, 3}, 0.8F, 1.0F));
    CHECK(e.notes[0].correction == Approx(0.8F));
    CHECK(e.notes[1].correction == 0.0F);
    CHECK(e.notes[2].drift_scale == 0.0F);
    CHECK_FALSE(correct_notes(e, {1}, 0.8F));
    REQUIRE(correct_notes(e, {}, 1.0F));
    CHECK(e.notes[1].correction == 1.0F);

    REQUIRE(move_notes(e, {3}, 0.5));
    e.notes[2].gain_db = -6.0F;
    REQUIRE(reset_notes(e, {3}));
    CHECK(e.notes[2].is_unedited());
    CHECK_FALSE(e.notes[0].is_unedited());
    REQUIRE(reset_notes(e, {}));
    CHECK(e.is_identity());
    CHECK_FALSE(reset_notes(e, {}));
}

TEST_CASE("contour decomposition separates drift from vibrato", "[tune][edit]") {
    const PitchContour c = contour();
    const PitchEdit e = edit();
    const NoteContour n = decompose_note(c, e.notes[2]);
    REQUIRE(n.size() == 200);
    for (std::size_t i = 0; i < n.size(); ++i) {
        const double t = static_cast<double>(n.first_frame + i) * kHop;
        const double drift = 0.6 * (t - 3.5);
        // Identity: target + drift + vibrato is the original curve.
        CHECK(n.pitch(i, 67.0, 1.0F, 1.0F) == Approx(c.frames[n.first_frame + i].midi).margin(1e-5));
        // The slow part follows the ramp, the vibrato stays out of it (within 8 cents, edges included).
        CHECK(std::fabs(n.drift[i] - drift) < 0.08);
        CHECK(std::fabs(n.pitch(i, 67.0, 0.0F, 0.0F) - 67.0) < 1e-6);
    }

    PitchEdit flat = e;
    flat.notes[2].vibrato_scale = 0.0F;
    flat.notes[2].drift_scale = 0.0F;
    flat.notes[2].offset_cents = 200.0F;
    const auto frames = edit_frames(c, flat);
    for (std::size_t i = 600; i < 800; ++i) {
        CHECK(frames[i].note_id == 3);
        CHECK(frames[i].source_midi + frames[i].shift_semitones == Approx(69.0).margin(1e-4));
    }
    CHECK(frames[100].shift_semitones == 0.0F); // first note untouched
    CHECK(frames[550].note_id == 0);            // between notes
}

TEST_CASE("short, unvoiced and empty note contours are safe", "[tune][edit]") {
    PitchContour c = contour();
    EditNote n = edit().notes[0];
    n.source_end_s = n.source_start_s + 0.03;
    CHECK(decompose_note(c, n).size() == 6);
    n.source_start_s = 4.5;
    n.source_end_s = 4.8; // silence
    const NoteContour silent = decompose_note(c, n);
    CHECK(silent.size() > 0);
    CHECK(silent.drift.front() == 0.0F);
    n.source_start_s = 40.0;
    n.source_end_s = 41.0;
    CHECK(decompose_note(c, n).size() == 0);
    CHECK(decompose_note(PitchContour{}, n).size() == 0);
}

TEST_CASE("time map keeps length and moves notes", "[tune][edit]") {
    PitchEdit e = edit();
    REQUIRE(move_notes(e, {3}, 0.4));
    const auto map = time_map(e);
    CHECK(source_to_output(map, 0.0) == Approx(0.0));
    CHECK(source_to_output(map, 5.0) == Approx(5.0));
    CHECK(source_to_output(map, 3.0) == Approx(3.4));
    CHECK(source_to_output(map, 3.5) == Approx(3.9));
    CHECK(source_to_output(map, 2.75) == Approx(2.95)); // the gap before it is stretched
    CHECK(output_to_source(map, 3.9) == Approx(3.5));
    double last = -1.0;
    for (double t = 0.0; t <= 5.0; t += 0.01) {
        const double o = source_to_output(map, t);
        CHECK(o >= last - 1e-12);
        last = o;
    }
}

TEST_CASE("dirty range covers what changed", "[tune][edit]") {
    const PitchEdit base = edit();
    PitchEdit pitch = base;
    pitch.notes[1].offset_cents = 50.0F;
    const auto note_span = dirty_range(base, pitch).value_or(std::pair{-1.0, -1.0});
    CHECK(note_span.first == Approx(1.5));
    CHECK(note_span.second == Approx(2.5));

    PitchEdit timing = base;
    REQUIRE(move_notes(timing, {3}, 0.4));
    const auto moved_span = dirty_range(base, timing).value_or(std::pair{-1.0, -1.0});
    CHECK(moved_span.first == Approx(2.5)); // from the note before it
    CHECK(moved_span.second == Approx(5.0));

    PitchEdit scale = base;
    scale.scale = {0, ScaleType::Major};
    CHECK_FALSE(dirty_range(base, scale).has_value()); // nothing uses the scale yet

    PitchEdit split = base;
    REQUIRE(split_note(split, 1, 1.0) != 0);
    CHECK_FALSE(dirty_range(base, split).has_value()); // splitting alone changes nothing audible
    CHECK_FALSE(dirty_range(split, base).has_value());
}

TEST_CASE("composing clip windows undoes a split and keeps both halves' edits", "[tune][edit]") {
    const PitchEdit base = [] {
        PitchEdit e = edit();
        e.notes[0].offset_cents = 20.0F;
        return e;
    }();
    // Two clips from a split at 3.5 s (inside note 3), still identical.
    auto same = compose_edits({{&base, 0.0, 3.5}, {&base, 3.5, 5.0}});
    REQUIRE(same.has_value());
    CHECK(*same == base);

    PitchEdit left = base;
    PitchEdit right = base;
    left.notes[1].offset_cents = -100.0F;
    right.notes[2].offset_cents = 300.0F;
    auto joined = compose_edits({{&left, 0.0, 3.5}, {&right, 3.5, 5.0}});
    REQUIRE(joined.has_value());
    REQUIRE(joined->notes.size() == 4); // note 3 stays cut: its halves differ
    CHECK(joined->notes[1].offset_cents == -100.0F);
    CHECK(joined->notes[2].offset_cents == 0.0F);
    CHECK(joined->notes[2].end_s == Approx(3.5));
    CHECK(joined->notes[3].offset_cents == 300.0F);
    CHECK(joined->notes[3].start_s == Approx(3.5));
    CHECK(joined->notes[3].id != joined->notes[2].id);
    CHECK(joined->next_note_id > joined->notes[3].id);

    // An unedited window contributes the detected notes.
    auto half = compose_edits({{nullptr, 0.0, 2.75}, {&right, 2.75, 5.0}});
    REQUIRE(half.has_value());
    REQUIRE(half->notes.size() == 3);
    CHECK(half->notes[0].offset_cents == 0.0F);
    CHECK(half->notes[2].offset_cents == 300.0F);
    CHECK_FALSE(compose_edits({{nullptr, 0.0, 1.0}, {nullptr, 1.0, 2.0}}).has_value());
}

TEST_CASE("sanitize repairs broken data", "[tune][edit]") {
    PitchEdit e;
    e.scale.key = 40;
    e.source_duration_s = 2.0;
    EditNote a;
    a.id = 5;
    a.source_start_s = 1.0;
    a.source_end_s = 1.5;
    a.start_s = 1.0;
    a.end_s = 1.5;
    EditNote b = a; // duplicate id, listed out of order, output overlapping
    b.source_start_s = 0.0;
    b.source_end_s = 0.6;
    b.start_s = 0.0;
    b.end_s = 1.2;
    b.offset_cents = 1e9F;
    b.gain_db = std::nanf("");
    EditNote bad = a;
    bad.source_end_s = bad.source_start_s;
    e.notes = {a, b, bad};
    sanitize(e);
    CHECK(e.scale.key == 4);
    REQUIRE(e.notes.size() == 2);
    CHECK(e.notes[0].source_start_s == 0.0);
    CHECK(e.notes[1].start_s >= e.notes[0].end_s);
    CHECK(e.notes[0].id != e.notes[1].id);
    CHECK(e.next_note_id > 5);
    CHECK(e.notes[0].offset_cents == kMaxOffsetCents);
    CHECK(e.notes[0].gain_db == 0.0F);
}

TEST_CASE("real analysis output makes a consistent edit", "[tune][edit]") {
    // 48 kHz, two tones with silence between.
    const double sr = 48000.0;
    std::vector<float> x(static_cast<std::size_t>(sr * 2.0), 0.0F);
    for (std::size_t i = 0; i < x.size(); ++i) {
        const double t = static_cast<double>(i) / sr;
        const double hz = t < 0.9 ? 220.0 : 330.0;
        if ((t > 0.2 && t < 0.8) || (t > 1.1 && t < 1.8)) {
            x[i] = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * hz * t));
        }
    }
    const AnalysisResult r = analyze(x.data(), x.size(), sr);
    const PitchEdit e = make_pitch_edit(r.notes, r.duration_s);
    REQUIRE(e.notes.size() == 2);
    CHECK(e.notes[0].detected_midi == Approx(57.0).margin(0.05));
    PitchContour c{r.hop_seconds, r.frames};
    CHECK(median_pitch(c, 1.2, 1.7).value() == Approx(64.02).margin(0.05));
}
