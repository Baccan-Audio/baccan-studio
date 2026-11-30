// Baccan Tune stage 5: the interval math and the harmony voices made from a melody's edit.
#include "tune/harmony.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <set>
#include <string>
#include <vector>

using namespace baccan::tune;
using Catch::Approx;

namespace {

constexpr Scale kCMajor{0, ScaleType::Major};
constexpr std::uint16_t kCChord = (1U << 0U) | (1U << 4U) | (1U << 7U); // C E G
constexpr std::uint16_t kAMinorChord = (1U << 9U) | (1U << 0U) | (1U << 4U);

HarmonyInterval up(int steps) {
    return {IntervalKind::Diatonic, steps};
}
HarmonyInterval semis(int amount) {
    return {IntervalKind::Semitones, amount};
}

EditNote note(std::uint32_t id, double from, double to, double midi) {
    EditNote n;
    n.id = id;
    n.source_start_s = n.start_s = from;
    n.source_end_s = n.end_s = to;
    n.detected_midi = midi;
    return n;
}

/// C4, E4 (touching), then G4 and B3 with gaps, in a 5 s recording.
PitchEdit melody() {
    PitchEdit e;
    e.source_duration_s = 5.0;
    e.notes = {note(1, 0.2, 1.0, 60.0), note(2, 1.0, 1.8, 64.0), note(3, 2.2, 3.0, 67.0), note(4, 3.5, 4.5, 59.0)};
    e.next_note_id = 5;
    return e;
}

double heard(const PitchEdit& e, std::size_t i, double transpose = 0.0) {
    return target_midi(e.notes.at(i), e.scale, transpose) + transpose;
}

HarmonyVoiceSettings voice(HarmonyInterval interval, float formant = 0.0F, float timing = 0.0F, float cents = 0.0F) {
    return {interval, formant, timing, cents};
}

} // namespace

TEST_CASE("harmony intervals: names, slugs and parsing", "[tune][harmony]") {
    CHECK(interval_slug(up(2)) == "third_up");
    CHECK(interval_slug(up(-4)) == "fifth_down");
    CHECK(interval_slug(up(0)) == "unison");
    CHECK(interval_slug(up(7)) == "octave_up");
    CHECK(interval_slug(up(-14)) == "two_octaves_down");
    CHECK(interval_slug(semis(4)) == "+4st");
    CHECK(interval_slug(semis(-7)) == "-7st");
    CHECK(interval_name(up(2)) == "Third above");
    CHECK(interval_name(up(-7)) == "Octave below");
    CHECK(interval_name(up(14)) == "Two octaves above");
    CHECK(interval_name(semis(1)) == "+1 semitone");
    CHECK(interval_name(semis(-5)) == "-5 semitones");

    for (int a = -kMaxDiatonicInterval; a <= kMaxDiatonicInterval; ++a) {
        CHECK(parse_interval(interval_slug(up(a))) == up(a));
        CHECK(parse_interval(interval_name(up(a))) == up(a));
    }
    for (int a = -kMaxSemitoneInterval; a <= kMaxSemitoneInterval; ++a) {
        CHECK(parse_interval(interval_slug(semis(a))) == semis(a));
    }
    CHECK(parse_interval("Fifth-Below") == up(-4));
    CHECK(parse_interval("third above") == up(2));
    CHECK(parse_interval("7st") == semis(7));
    for (const char* bad : {"", "third", "ninth_sideways", "+25st", "st", "+st", "3.5st", "unison_up_up", "_up"}) {
        INFO(bad);
        CHECK_FALSE(parse_interval(bad).has_value());
    }
    CHECK(is_valid(up(14)));
    CHECK_FALSE(is_valid(up(15)));
    CHECK_FALSE(is_valid(semis(25)));

    for (int t = 0; t < kScaleTypeCount; ++t) {
        const auto type = static_cast<ScaleType>(t);
        const bool seven = type != ScaleType::Chromatic && type != ScaleType::MajorPentatonic &&
                           type != ScaleType::MinorPentatonic && type != ScaleType::Blues;
        INFO(scale_type_slug(type));
        CHECK(is_seven_note(type) == seven);
    }
}

TEST_CASE("harmony pitches: steps of the key, octaves and fixed intervals", "[tune][harmony]") {
    // A third above every degree of C major: major or minor thirds, as the key has them.
    const std::array<int, 7> lead{60, 62, 64, 65, 67, 69, 71};
    const std::array<int, 7> third_up{64, 65, 67, 69, 71, 72, 74};
    const std::array<int, 7> third_down{57, 59, 60, 62, 64, 65, 67};
    const std::array<int, 7> fifth_up{67, 69, 71, 72, 74, 76, 77}; // B -> F is a diminished fifth
    for (std::size_t i = 0; i < lead.size(); ++i) {
        CHECK(harmony_pitch(lead[i], kCMajor, up(2)) == Approx(third_up[i]));
        CHECK(harmony_pitch(lead[i], kCMajor, up(-2)) == Approx(third_down[i]));
        CHECK(harmony_pitch(lead[i], kCMajor, up(4)) == Approx(fifth_up[i]));
        CHECK(harmony_pitch(lead[i], kCMajor, up(7)) == Approx(lead[i] + 12));
        CHECK(harmony_pitch(lead[i], kCMajor, up(-14)) == Approx(lead[i] - 24));
        CHECK(harmony_pitch(lead[i], kCMajor, up(9)) == Approx(third_up[i] + 12)); // a tenth
    }
    // Steps of the key land on its notes, however the melody is tuned.
    CHECK(harmony_pitch(60.35, kCMajor, up(2)) == Approx(64.0));
    CHECK(harmony_pitch(63.7, kCMajor, up(2)) == Approx(67.0));
    // Parallel intervals keep the singer's tuning.
    CHECK(harmony_pitch(60.35, kCMajor, up(0)) == Approx(60.35));
    CHECK(harmony_pitch(60.35, kCMajor, up(-7)) == Approx(48.35));
    CHECK(harmony_pitch(66.2, kCMajor, semis(4)) == Approx(70.2));
    // A note outside the key counts as its neighbour in the key (the lower one on a tie).
    CHECK(harmony_pitch(66.0, kCMajor, up(2)) == Approx(69.0)); // F# -> F -> A
    CHECK(harmony_pitch(66.0, kCMajor, up(7)) == Approx(78.0)); // its octave is exact
    // Other keys.
    const Scale d_minor{2, ScaleType::NaturalMinor};
    CHECK(harmony_pitch(62.0, d_minor, up(2)) == Approx(65.0));
    CHECK(harmony_pitch(69.0, d_minor, up(2)) == Approx(72.0));
    const Scale a_harmonic{9, ScaleType::HarmonicMinor};
    CHECK(harmony_pitch(68.0, a_harmonic, up(2)) == Approx(71.0)); // G# -> B
    CHECK(harmony_pitch(64.0, a_harmonic, up(2)) == Approx(68.0)); // E -> G#
}

TEST_CASE("harmony voices fit the chord only where they would clash", "[tune][harmony]") {
    CHECK(follow_chord(64.0, 71, kCChord) == 72);  // E sung, fifth B: moves to C
    CHECK(follow_chord(60.0, 64, kCChord) == 64);  // already a chord note
    CHECK(follow_chord(62.0, 65, kCChord) == 65);  // D is a passing note: parallel third
    CHECK(follow_chord(64.0, 65, kCChord) == 67);  // never closer than a minor third to the melody
    CHECK(follow_chord(60.0, 57, kCChord) == 55);  // below: A moves down to G
    CHECK(follow_chord(64.0, 71, 0) == 71);        // no chord
    CHECK(follow_chord(60.2, 60, kCChord) == 60);  // no side: nothing to fit
    // Candidates already sung by another voice are skipped; with none left the key's note stays.
    const std::array<int, 1> taken{72};
    CHECK(follow_chord(64.0, 71, kCChord, taken) == 71);
    // Equally near candidates: the one further from the melody.
    const std::uint16_t chord = (1U << 4U) | (1U << 7U) | (1U << 11U); // E G B
    CHECK(follow_chord(64.0, 69, chord) == 71); // A: G and B are two and three away; B is within two
    const std::uint16_t both = (1U << 0U) | (1U << 4U) | (1U << 8U); // C E G#
    CHECK(follow_chord(60.0, 66, both) == 68);
}

TEST_CASE("harmony voices re-pitch a copy of the melody's edit", "[tune][harmony]") {
    PitchEdit lead = melody();
    lead.notes[0].offset_cents = 25.0F; // tuned by hand: heard 60.25
    lead.notes[1].correction = 1.0F;
    lead.notes[1].detected_midi = 64.3; // corrected to E
    lead.scale = kCMajor;
    lead.notes[2].vibrato_scale = 0.5F;
    lead.notes[2].drift_scale = 0.25F;
    lead.notes[2].formant_cents = 100.0F;
    lead.notes[3].gain_db = kMinNoteGainDb; // muted
    const PitchEdit original = lead;

    HarmonyContext context;
    context.key = kCMajor;
    const auto voices = make_harmony_voices(
        lead, context, {voice(up(2)), voice(up(-7), -200.0F), voice(up(0)), voice(semis(5))});
    REQUIRE(voices.size() == 4);
    CHECK(lead == original);

    const PitchEdit& third = voices[0].edit;
    REQUIRE(third.notes.size() == 4);
    CHECK(third.scale == kCMajor);
    const std::array<double, 4> expected{64.0, 67.0, 71.0, 62.0};
    for (std::size_t i = 0; i < 4; ++i) {
        CHECK(heard(third, i) == Approx(expected[i]).margin(1e-3));
        CHECK(third.notes[i].correction == 0.0F);
        CHECK(third.notes[i].id == lead.notes[i].id);
        CHECK(third.notes[i].start_s == lead.notes[i].start_s);
        CHECK(third.notes[i].end_s == lead.notes[i].end_s);
        CHECK(third.notes[i].vibrato_scale == lead.notes[i].vibrato_scale);
        CHECK(third.notes[i].drift_scale == lead.notes[i].drift_scale);
        CHECK(third.notes[i].gain_db == lead.notes[i].gain_db); // a muted note stays muted
    }
    CHECK(voices[0].chord_adjusted == 0);
    // Parallel voices follow what is heard, correction included.
    CHECK(heard(voices[1].edit, 0) == Approx(48.25).margin(1e-3));
    CHECK(heard(voices[1].edit, 1) == Approx(52.0).margin(1e-3));
    CHECK(voices[1].edit.notes[2].formant_cents == Approx(-100.0F));
    CHECK(heard(voices[2].edit, 0) == Approx(60.25).margin(1e-3));
    CHECK(heard(voices[3].edit, 0) == Approx(65.25).margin(1e-3));
    CHECK(voices[3].edit.notes[0].offset_cents == Approx(525.0F));
}

TEST_CASE("harmony voices of a varispeed clip are in tune with what is heard", "[tune][harmony]") {
    PitchEdit lead = melody();
    HarmonyContext context;
    context.key = kCMajor;
    context.transpose = 2.0; // the clip plays two semitones up: C sounds as D
    const auto voices = make_harmony_voices(lead, context, {voice(up(2)), voice(up(7))});
    CHECK(heard(voices[0].edit, 0, 2.0) == Approx(65.0).margin(1e-3)); // D -> F
    CHECK(voices[0].edit.notes[0].offset_cents == Approx(300.0F));
    CHECK(heard(voices[1].edit, 0, 2.0) == Approx(74.0).margin(1e-3));
    CHECK(voices[1].edit.notes[0].offset_cents == Approx(1200.0F));
}

TEST_CASE("harmony voices follow chord regions without doubling each other", "[tune][harmony]") {
    PitchEdit lead = melody(); // C4, E4, G4, B3
    HarmonyContext context;
    context.key = kCMajor;
    context.chords = {{0.0, 2.1, kCChord}, {2.1, 5.0, kAMinorChord}};
    const auto voices = make_harmony_voices(lead, context, {voice(up(2)), voice(up(4))});
    const PitchEdit& third = voices[0].edit;
    const PitchEdit& fifth = voices[1].edit;
    CHECK(heard(third, 0) == Approx(64.0).margin(1e-3));
    CHECK(heard(fifth, 0) == Approx(67.0).margin(1e-3));
    CHECK(heard(third, 1) == Approx(67.0).margin(1e-3)); // E sung: third G fits
    CHECK(heard(fifth, 1) == Approx(72.0).margin(1e-3)); // fifth B moves to C
    CHECK(voices[1].chord_adjusted >= 1);
    // G4 over A minor is not a chord note: both voices stay parallel.
    CHECK(heard(third, 2) == Approx(71.0).margin(1e-3));
    CHECK(heard(fifth, 2) == Approx(74.0).margin(1e-3));
    for (std::size_t i = 0; i < lead.notes.size(); ++i) {
        CHECK(std::abs(heard(third, i) - heard(fifth, i)) > 0.5);
    }
    // An octave never gives way to a chord, and a chord that covers too little of a note is ignored.
    context.chords = {{0.0, 0.5, (1U << 2U)}};
    const auto short_cover = make_harmony_voices(lead, context, {voice(up(4)), voice(up(7))});
    CHECK(short_cover[0].chord_adjusted == 0);
    CHECK(heard(short_cover[1].edit, 1) == Approx(76.0).margin(1e-3));
}

TEST_CASE("harmony timing and tuning variation is bounded, repeatable and keeps the notes in order",
          "[tune][harmony]") {
    const PitchEdit lead = melody();
    HarmonyContext context;
    context.key = kCMajor;
    context.seed = 42;
    const std::vector<HarmonyVoiceSettings> settings{voice(up(0), 0.0F, 30.0F, 12.0F),
                                                     voice(up(0), 0.0F, 30.0F, 12.0F)};
    const auto a = make_harmony_voices(lead, context, settings);
    const auto b = make_harmony_voices(lead, context, settings);
    CHECK(a[0].edit == b[0].edit);
    CHECK(a[1].edit == b[1].edit);
    CHECK_FALSE(a[0].edit == a[1].edit); // two voices vary differently
    context.seed = 43;
    CHECK_FALSE(make_harmony_voices(lead, context, settings)[0].edit == a[0].edit);

    for (std::uint64_t seed = 0; seed < 200; ++seed) {
        context.seed = seed;
        context.rate = seed % 2 == 0 ? 1.0 : 2.0; // 30 heard ms are 60 source ms at double speed
        const auto made = make_harmony_voices(lead, context, settings);
        for (const HarmonyVoiceEdit& v : made) {
            REQUIRE(v.edit.notes.size() == lead.notes.size());
            for (std::size_t i = 0; i < lead.notes.size(); ++i) {
                const EditNote& n = v.edit.notes[i];
                const EditNote& was = lead.notes[i];
                CHECK(std::fabs(n.offset_cents) <= 12.0F + 1e-3F);
                CHECK(std::fabs(n.start_s - was.start_s) <= 0.030 * context.rate + 1e-9);
                CHECK(std::fabs(n.end_s - was.end_s) <= 0.030 * context.rate + 1e-9);
                CHECK(n.duration_s() >= 0.6 * was.duration_s() - 1e-9);
                CHECK(n.source_start_s == was.source_start_s);
                CHECK(n.start_s >= 0.0);
                CHECK(n.end_s <= v.edit.source_duration_s);
                if (i > 0) {
                    CHECK(n.start_s >= v.edit.notes[i - 1].end_s - 1e-9);
                }
            }
            // The two touching notes still touch.
            CHECK(v.edit.notes[1].start_s == Approx(v.edit.notes[0].end_s).margin(1e-9));
        }
    }
    // Something does move.
    context.rate = 1.0;
    context.seed = 1;
    const auto moved = make_harmony_voices(lead, context, settings);
    double shift = 0.0;
    float detune = 0.0F;
    for (std::size_t i = 0; i < lead.notes.size(); ++i) {
        shift += std::fabs(moved[0].edit.notes[i].start_s - lead.notes[i].start_s);
        detune += std::fabs(moved[0].edit.notes[i].offset_cents);
    }
    CHECK(shift > 0.005);
    CHECK(detune > 1.0F);
    // Without it nothing moves.
    const auto still = make_harmony_voices(lead, context, {voice(up(0))});
    CHECK(still[0].edit.notes == lead.notes);
}
