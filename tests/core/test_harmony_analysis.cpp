// Symbolic harmony analysis on synthetic material whose key and chords are known.

#include "core/harmony_analysis.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

using namespace baccan::core;

namespace {

using Notes = std::vector<MidiNote>;

void add(Notes& notes, int pitch, double start, double length) {
    MidiNote n;
    n.note_id = static_cast<std::uint32_t>(notes.size() + 1);
    n.pitch = static_cast<std::uint8_t>(pitch);
    n.start_beat = start;
    n.length_beats = length;
    notes.push_back(n);
}

/// Eighth-note arpeggio of `tones` filling [start, start + length).
void arpeggio(Notes& notes, const std::vector<int>& tones, double start, double length) {
    std::size_t i = 0;
    for (double t = 0.0; t < length - 1e-9; t += 0.5, ++i) {
        add(notes, tones[i % tones.size()], start + t, 0.5);
    }
}

void block(Notes& notes, const std::vector<int>& tones, double start, double length) {
    for (const int pitch : tones) {
        add(notes, pitch, start, length);
    }
}

std::vector<std::string> bars_of(const HarmonyAnalysis& a) {
    return a.bar_chords;
}

std::string key_of(const HarmonyAnalysis& a) {
    return a.key.key ? a.key.key->name() : std::string{};
}

// MIDI note numbers of the triads used below (root position around C3).
const std::vector<int> kDm{50, 53, 57};
const std::vector<int> kBb{46, 50, 53};
const std::vector<int> kF{53, 57, 60};
const std::vector<int> kC{48, 52, 55};

Notes d_minor_song() {
    Notes notes;
    const std::array<const std::vector<int>*, 4> chords{&kDm, &kBb, &kF, &kC};
    for (int bar = 0; bar < 4; ++bar) {
        arpeggio(notes, *chords[static_cast<std::size_t>(bar)], bar * 4.0, 4.0);
    }
    // A melody that rests on D: it opens and closes the phrase.
    add(notes, 74, 0.0, 2.0);  // D
    add(notes, 77, 2.0, 2.0);  // F
    add(notes, 74, 4.0, 4.0);  // D over Bb
    add(notes, 72, 8.0, 2.0);  // C
    add(notes, 69, 10.0, 2.0); // A
    add(notes, 76, 12.0, 2.0); // E
    add(notes, 74, 14.0, 2.0); // D
    return notes;
}

} // namespace

TEST_CASE("A C major scale melody is C major", "[harmony]") {
    Notes notes;
    const std::array<int, 8> scale{60, 62, 64, 65, 67, 69, 71, 72};
    for (std::size_t i = 0; i < scale.size(); ++i) {
        add(notes, scale[i], static_cast<double>(i), 1.0);
    }
    const HarmonyAnalysis a = analyze_harmony(notes, 4.0);
    CHECK(key_of(a) == "C major");
    CHECK(a.monophonic);
    CHECK(a.note_count == 8);
    CHECK(a.distinct_pitch_classes == 7);
    CHECK(a.key.confidence > 0.0);
    // eight notes are not much: the result says so
    CHECK(a.key.reason.find("only 8 notes") != std::string::npos);
    REQUIRE(a.bar_chords.size() == 2);
    // a bare melody only implies harmony, with low confidence
    for (const ChordSpan& c : a.chords) {
        CHECK_FALSE(c.no_chord);
        CHECK(c.confidence < 0.7);
    }
    CHECK(a.bar_chords[0] == "C");
}

TEST_CASE("A D minor melody over Dm-Bb-F-C arpeggios is D minor and names F major as the relative",
          "[harmony]") {
    const HarmonyAnalysis a = analyze_harmony(d_minor_song(), 4.0);
    CHECK(key_of(a) == "D minor");
    CHECK(bars_of(a) == std::vector<std::string>{"Dm", "Bb", "F", "C"});
    CHECK(a.progression == "Dm | Bb | F | C");
    CHECK(a.roman_progression == "i | VI | III | VII");
    CHECK_FALSE(a.monophonic);
    // The melody rests on D, so this is a clear case; the relative key is still the runner-up.
    CHECK_FALSE(a.key.relative_ambiguity);
    REQUIRE(a.key.alternative.has_value());
    CHECK(a.key.alternative->name() == "F major");
    CHECK(a.key.confidence > 0.6);
    CHECK(a.key.confidence < 1.0);
    CHECK(a.key.margin > 0.1);
}

TEST_CASE("The Dm-Bb-F-C arpeggios alone are D minor, flagged as ambiguous with F major", "[harmony]") {
    Notes notes;
    arpeggio(notes, kDm, 0.0, 4.0);
    arpeggio(notes, kBb, 4.0, 4.0);
    arpeggio(notes, kF, 8.0, 4.0);
    arpeggio(notes, kC, 12.0, 4.0);
    const HarmonyAnalysis a = analyze_harmony(notes, 4.0);
    CHECK(a.progression == "Dm | Bb | F | C");
    REQUIRE(a.key.key.has_value());
    REQUIRE(a.key.alternative.has_value());
    // The same pitches make F major: the ambiguity is reported, not hidden.
    CHECK(a.key.relative_ambiguity);
    std::vector<std::string> both{a.key.key->name(), a.key.alternative->name()};
    std::ranges::sort(both);
    CHECK(both == std::vector<std::string>{"D minor", "F major"});
    CHECK(a.key.confidence <= 0.6);
    CHECK(a.key.reason.find("share the same notes") != std::string::npos);
}

TEST_CASE("A loop without tonal cues reports the relative-key ambiguity", "[harmony]") {
    // Am F C G, two notes of evidence for each side: both readings are legitimate.
    Notes notes;
    block(notes, {45, 48, 52}, 0.0, 4.0);
    block(notes, {53, 57, 60}, 4.0, 4.0);
    block(notes, {48, 52, 55}, 8.0, 4.0);
    block(notes, {55, 59, 62}, 12.0, 4.0);
    const HarmonyAnalysis a = analyze_harmony(notes, 4.0);
    REQUIRE(a.key.key.has_value());
    REQUIRE(a.key.alternative.has_value());
    CHECK(a.key.relative_ambiguity);
    std::vector<std::string> both{a.key.key->name(), a.key.alternative->name()};
    std::ranges::sort(both);
    CHECK(both == std::vector<std::string>{"A minor", "C major"});
    CHECK(a.key.confidence <= 0.6);
    CHECK(bars_of(a) == std::vector<std::string>{"Am", "F", "C", "G"});
}

TEST_CASE("A key change is located and the first key is suggested", "[harmony]") {
    Notes notes;
    const std::array<std::vector<int>, 4> c_major{{{48, 52, 55}, {53, 57, 60}, {55, 59, 62}, {48, 52, 55}}};
    const std::array<std::vector<int>, 4> e_major{{{52, 56, 59}, {57, 61, 64}, {47, 51, 54}, {52, 56, 59}}};
    for (int bar = 0; bar < 4; ++bar) {
        arpeggio(notes, c_major[static_cast<std::size_t>(bar)], bar * 4.0, 4.0);
        arpeggio(notes, e_major[static_cast<std::size_t>(bar)], 16.0 + bar * 4.0, 4.0);
    }
    const HarmonyAnalysis a = analyze_harmony(notes, 4.0);
    REQUIRE(a.key_sections.size() == 2);
    CHECK(a.key_sections[0].key.name() == "C major");
    CHECK(a.key_sections[0].first_bar == 0);
    CHECK(a.key_sections[0].bar_count == 4);
    CHECK(a.key_sections[1].key.name() == "E major");
    CHECK(a.key_sections[1].first_bar == 4);
    CHECK(key_of(a) == "C major");
    REQUIRE(a.key.alternative.has_value());
    CHECK(a.key.alternative->name() == "E major");
    CHECK(a.key.confidence <= 0.5);
    CHECK(a.key.reason.find("key changes") != std::string::npos);
    CHECK(a.progression == "C | F | G | C | E | A | B | E");
}

TEST_CASE("A modulation to the dominant is located too", "[harmony]") {
    Notes notes;
    const std::array<std::vector<int>, 4> first{{{48, 52, 55}, {53, 57, 60}, {55, 59, 62}, {48, 52, 55}}};
    const std::array<std::vector<int>, 4> second{{{55, 59, 62}, {48, 52, 55}, {50, 54, 57}, {55, 59, 62}}};
    for (int bar = 0; bar < 8; ++bar) {
        arpeggio(notes, first[static_cast<std::size_t>(bar % 4)], bar * 4.0, 4.0);
        arpeggio(notes, second[static_cast<std::size_t>(bar % 4)], 32.0 + bar * 4.0, 4.0);
    }
    const HarmonyAnalysis a = analyze_harmony(notes, 4.0);
    REQUIRE(a.key_sections.size() == 2);
    CHECK(a.key_sections[0].key.name() == "C major");
    CHECK(a.key_sections[1].key.name() == "G major");
    CHECK(a.key_sections[1].first_bar == 8);
}

TEST_CASE("A repeating loop is not mistaken for a key change", "[harmony]") {
    Notes notes;
    for (int rep = 0; rep < 4; ++rep) {
        for (const MidiNote& n : d_minor_song()) {
            add(notes, n.pitch, n.start_beat + rep * 16.0, n.length_beats);
        }
    }
    const HarmonyAnalysis a = analyze_harmony(notes, 4.0);
    CHECK(a.key_sections.empty());
    CHECK(key_of(a) == "D minor");
    CHECK(a.bar_chords.size() == 16);
}

TEST_CASE("Too few notes never produce a key", "[harmony]") {
    Notes notes;
    add(notes, 60, 0.0, 1.0);
    add(notes, 64, 1.0, 1.0);
    add(notes, 67, 2.0, 1.0);
    const HarmonyAnalysis a = analyze_harmony(notes, 4.0);
    CHECK_FALSE(a.key.key.has_value());
    CHECK_FALSE(a.key.alternative.has_value());
    CHECK(a.key.confidence == 0.0);
    CHECK(a.key.reason.find("only 3 notes") != std::string::npos);
    CHECK(a.roman_progression.empty());

    // Many notes, one pitch: still no key.
    Notes drone;
    for (int i = 0; i < 16; ++i) {
        add(drone, 38, i, 1.0);
    }
    const HarmonyAnalysis d = analyze_harmony(drone, 4.0);
    CHECK_FALSE(d.key.key.has_value());
    CHECK(d.progression == "N.C. | N.C. | N.C. | N.C.");
}

TEST_CASE("No notes, chromatic material and broken notes", "[harmony]") {
    const HarmonyAnalysis none = analyze_harmony(Notes{}, 4.0);
    CHECK_FALSE(none.key.key.has_value());
    CHECK(none.key.reason == "no notes to analyse");
    CHECK(none.chords.empty());
    CHECK(none.progression.empty());

    Notes chromatic;
    for (int i = 0; i < 24; ++i) {
        add(chromatic, 60 + i % 12, i * 0.5, 0.5);
    }
    const HarmonyAnalysis c = analyze_harmony(chromatic, 4.0);
    CHECK_FALSE(c.key.key.has_value());
    CHECK(c.key.reason.find("do not fit") != std::string::npos);

    Notes broken;
    add(broken, 60, std::nan(""), 1.0);
    add(broken, 60, 0.0, -1.0);
    add(broken, 60, 0.0, 0.0);
    add(broken, 60, 0.0, INFINITY);
    const HarmonyAnalysis b = analyze_harmony(broken, 4.0);
    CHECK(b.note_count == 0);

    // An absurd position is capped, not allocated.
    Notes far;
    add(far, 60, 1e15, 1.0);
    HarmonyOptions options;
    options.max_bars = 8;
    CHECK(analyze_harmony(far, 4.0, options).bar_chords.size() == 8);
}

TEST_CASE("Chord qualities are told apart", "[harmony]") {
    const auto symbol = [](const std::vector<int>& tones) {
        Notes notes;
        block(notes, tones, 0.0, 4.0);
        // A C major context so that a key exists and spells the roots.
        block(notes, {48, 52, 55}, 4.0, 4.0);
        block(notes, {55, 59, 62}, 8.0, 4.0);
        block(notes, {48, 52, 55}, 12.0, 4.0);
        return analyze_harmony(notes, 4.0).bar_chords.front();
    };
    CHECK(symbol({48, 52, 55}) == "C");
    CHECK(symbol({50, 53, 57}) == "Dm");
    CHECK(symbol({47, 50, 53}) == "Bdim");
    CHECK(symbol({48, 52, 55, 59}) == "Cmaj7");
    CHECK(symbol({50, 53, 57, 60}) == "Dm7");
    CHECK(symbol({43, 47, 50, 53}) == "G7");
    CHECK(symbol({47, 50, 53, 57}) == "Bm7b5");
    CHECK(symbol({43, 48, 50}) == "Gsus4");
    CHECK(symbol({48, 50, 55}) == "Csus2");
    // spelled for the detected key: Ab or G#
    CHECK((symbol({44, 47, 50, 53}) == "Abdim7" || symbol({44, 47, 50, 53}) == "G#dim7"));
}

TEST_CASE("Passing notes do not change the chord", "[harmony]") {
    Notes notes;
    for (int bar = 0; bar < 4; ++bar) {
        block(notes, {48, 52, 55}, bar * 4.0, 4.0);
        // short chromatic and diatonic passing notes
        add(notes, 74, bar * 4.0 + 1.5, 0.25);
        add(notes, 77, bar * 4.0 + 2.5, 0.25);
        add(notes, 71, bar * 4.0 + 3.75, 0.25);
    }
    const HarmonyAnalysis a = analyze_harmony(notes, 4.0);
    CHECK(a.progression == "C | C | C | C");
    // equal consecutive spans are merged into one
    REQUIRE(a.chords.size() == 1);
    CHECK(a.chords[0].start_beat == 0.0);
    CHECK(a.chords[0].length_beats == Catch::Approx(16.0));
}

TEST_CASE("A bar that changes harmony is split at the half bar", "[harmony]") {
    Notes notes;
    block(notes, {36, 52, 55, 60}, 0.0, 2.0); // C
    block(notes, {45, 52, 57, 60}, 2.0, 2.0); // Am
    block(notes, {41, 53, 57, 60}, 4.0, 4.0); // F
    block(notes, {43, 55, 59, 62}, 8.0, 4.0); // G
    block(notes, {36, 52, 55, 60}, 12.0, 4.0);
    const HarmonyAnalysis a = analyze_harmony(notes, 4.0);
    CHECK(a.bar_chords == std::vector<std::string>{"C Am", "F", "G", "C"});
    CHECK(a.progression == "C Am | F | G | C");
    REQUIRE(a.chords.size() == 5);
    CHECK(a.chords[1].symbol == "Am");
    CHECK(a.chords[1].start_beat == Catch::Approx(2.0));
    CHECK(a.chords[1].length_beats == Catch::Approx(2.0));
    CHECK(a.chords[1].bar == 0);

    HarmonyOptions whole;
    whole.allow_half_bars = false;
    CHECK(analyze_harmony(notes, 4.0, whole).bar_chords.front().find(' ') == std::string::npos);
}

TEST_CASE("An arpeggio spread over a bar is not split", "[harmony]") {
    Notes notes;
    for (int bar = 0; bar < 4; ++bar) {
        add(notes, 48, bar * 4.0, 1.0);
        add(notes, 52, bar * 4.0 + 1.0, 1.0);
        add(notes, 55, bar * 4.0 + 2.0, 1.0);
        add(notes, 60, bar * 4.0 + 3.0, 1.0);
    }
    CHECK(analyze_harmony(notes, 4.0).progression == "C | C | C | C");
}

TEST_CASE("3/4 and 6/8 bars", "[harmony]") {
    CHECK(harmony_split_beats(4, 4) == 2.0);
    CHECK(harmony_split_beats(2, 4) == 1.0);
    CHECK(harmony_split_beats(3, 4) == 0.0);
    CHECK(harmony_split_beats(6, 8) == 1.5);
    CHECK(harmony_split_beats(12, 8) == 3.0);
    CHECK(harmony_split_beats(7, 8) == 0.0);

    // G major waltz: G C D G, bass on one, chord on two and three.
    Notes waltz;
    const std::array<std::pair<int, std::vector<int>>, 4> bars{{{43, {59, 62}}, {48, {52, 55}}, {50, {54, 57}},
                                                                {43, {59, 62}}}};
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const double s = static_cast<double>(i) * 3.0;
        add(waltz, bars[i].first, s, 1.0);
        block(waltz, bars[i].second, s + 1.0, 1.0);
        block(waltz, bars[i].second, s + 2.0, 1.0);
    }
    const HarmonyAnalysis w = analyze_harmony(waltz, 3.0);
    CHECK(key_of(w) == "G major");
    CHECK(w.progression == "G | C | D | G");

    // 6/8 (three quarter notes), A minor: Am Dm E Am, with the harmony changing inside bar 3.
    Notes jig;
    std::vector<HarmonyBar> grid;
    for (int i = 0; i < 4; ++i) {
        grid.push_back({i * 3.0, 3.0, harmony_split_beats(6, 8)});
    }
    arpeggio(jig, {45, 48, 52}, 0.0, 3.0);
    arpeggio(jig, {50, 53, 57}, 3.0, 3.0);
    arpeggio(jig, {50, 53, 57}, 6.0, 1.5);
    arpeggio(jig, {40, 44, 47}, 7.5, 1.5);
    arpeggio(jig, {45, 48, 52}, 9.0, 3.0);
    const HarmonyAnalysis j = analyze_harmony(jig, grid);
    CHECK(key_of(j) == "A minor");
    CHECK(j.progression == "Am | Dm | Dm E | Am");
    REQUIRE(j.chords.size() == 4); // Dm is merged across bars 2 and 3
    CHECK(j.chords[1].length_beats == Catch::Approx(4.5));
}

TEST_CASE("Spelling follows the key", "[harmony]") {
    CHECK(MusicalKey{10, KeyMode::Major}.name() == "Bb major");
    CHECK(MusicalKey{6, KeyMode::Minor}.name() == "F# minor");
    CHECK(MusicalKey{2, KeyMode::Minor}.relative().name() == "F major");
    CHECK(MusicalKey{5, KeyMode::Major}.relative().name() == "D minor");
    const std::optional<MusicalKey> d_minor = MusicalKey{2, KeyMode::Minor};
    CHECK(spell_pitch_class(10, d_minor) == "Bb");
    CHECK(spell_pitch_class(1, d_minor) == "C#"); // leading tone
    const std::optional<MusicalKey> e_major = MusicalKey{4, KeyMode::Major};
    CHECK(spell_pitch_class(8, e_major) == "G#");
    // every key name has the same form
    for (int pc = 0; pc < 12; ++pc) {
        for (const KeyMode mode : {KeyMode::Major, KeyMode::Minor}) {
            const std::string name = MusicalKey{pc, mode}.name();
            CHECK((name.front() >= 'A' && name.front() <= 'G'));
            const std::string suffix = mode == KeyMode::Major ? " major" : " minor";
            REQUIRE(name.ends_with(suffix));
            const std::string accidental = name.substr(1, name.size() - 1 - suffix.size());
            CHECK((accidental.empty() || accidental == "#" || accidental == "b"));
        }
    }
}

TEST_CASE("The result does not depend on the order of the notes", "[harmony]") {
    const Notes forward = d_minor_song();
    Notes backward(forward.rbegin(), forward.rend());
    const HarmonyAnalysis a = analyze_harmony(forward, 4.0);
    const HarmonyAnalysis b = analyze_harmony(backward, 4.0);
    CHECK(a.progression == b.progression);
    CHECK(a.key.key == b.key.key);
    CHECK(a.key.confidence == b.key.confidence);
}

// ---- measured accuracy over a battery of progressions ----------------------------------------

namespace {

struct Degree {
    int semitones; ///< above the tonic
    bool minor;
};

struct Progression {
    const char* name;
    KeyMode mode;
    std::array<Degree, 4> degrees;
};

constexpr std::array<Progression, 8> kProgressions{{
    {"I-IV-V-I", KeyMode::Major, {{{0, false}, {5, false}, {7, false}, {0, false}}}},
    {"I-V-vi-IV", KeyMode::Major, {{{0, false}, {7, false}, {9, true}, {5, false}}}},
    {"I-vi-IV-V", KeyMode::Major, {{{0, false}, {9, true}, {5, false}, {7, false}}}},
    {"I-ii-V-I", KeyMode::Major, {{{0, false}, {2, true}, {7, false}, {0, false}}}},
    {"i-iv-v-i", KeyMode::Minor, {{{0, true}, {5, true}, {7, true}, {0, true}}}},
    {"i-iv-V-i", KeyMode::Minor, {{{0, true}, {5, true}, {7, false}, {0, true}}}},
    {"i-VI-III-VII", KeyMode::Minor, {{{0, true}, {8, false}, {3, false}, {10, false}}}},
    {"i-VII-VI-V", KeyMode::Minor, {{{0, true}, {10, false}, {8, false}, {7, false}}}},
}};

enum class Texture { Block, Arpeggio, Band };

/// Small deterministic generator (the melody must not depend on the C++ library).
struct Rng {
    std::uint32_t state;
    int below(int n) {
        state = state * 1664525U + 1013904223U;
        return static_cast<int>((state >> 16U) % static_cast<std::uint32_t>(n));
    }
};

Notes render(const Progression& p, int tonic, Texture texture, std::uint32_t seed) {
    Rng rng{seed};
    Notes notes;
    for (int bar = 0; bar < 4; ++bar) {
        const Degree d = p.degrees[static_cast<std::size_t>(bar)];
        const int root = 48 + (tonic + d.semitones) % 12;
        const std::vector<int> triad{root, root + (d.minor ? 3 : 4), root + 7};
        const double s = bar * 4.0;
        switch (texture) {
        case Texture::Block: block(notes, triad, s, 4.0); break;
        case Texture::Arpeggio: arpeggio(notes, triad, s, 4.0); break;
        case Texture::Band: {
            add(notes, root - 12, s, 2.0); // bass
            add(notes, root - 12, s + 2.0, 2.0);
            for (const double beat : {0.0, 1.5, 3.0}) {
                block(notes, {triad[0] + 12, triad[1] + 12, triad[2] + 12}, s + beat, 0.9);
            }
            // melody: chord tones on the beats, scale-step passing notes between them
            for (int beat = 0; beat < 4; ++beat) {
                const int tone = triad[static_cast<std::size_t>(rng.below(3))] + 24;
                add(notes, tone, s + beat, 0.75);
                add(notes, tone + (rng.below(2) == 0 ? 2 : -2), s + beat + 0.75, 0.25);
            }
            break;
        }
        }
    }
    return notes;
}

std::string expected_symbol(const Degree& d, int tonic, const MusicalKey& key) {
    return spell_pitch_class(tonic + d.semitones, key) + (d.minor ? "m" : "");
}

} // namespace

TEST_CASE("Measured accuracy on known progressions in many keys", "[harmony][accuracy]") {
    int cases = 0;
    int key_right = 0;
    int relative_slips = 0;
    int bars = 0;
    int chords_right = 0;
    double most_confident_miss = 0.0;
    // i-VI-III-VII uses the same chords as vi-IV-I-V of the relative major: it is ambiguous by
    // design and counted apart from the seven unambiguous progressions.
    int clear_cases = 0;
    int clear_right = 0;
    for (const Texture texture : {Texture::Block, Texture::Arpeggio, Texture::Band}) {
        for (const Progression& p : kProgressions) {
            for (int tonic = 0; tonic < 12; ++tonic) {
                const MusicalKey truth{tonic, p.mode};
                const Notes notes = render(p, tonic, texture,
                                           static_cast<std::uint32_t>(tonic * 131 + cases));
                const HarmonyAnalysis a = analyze_harmony(notes, 4.0);
                ++cases;
                const bool right = a.key.key == truth;
                key_right += right ? 1 : 0;
                relative_slips += !right && a.key.key == truth.relative() ? 1 : 0;
                const bool clear = std::string_view(p.name) != "i-VI-III-VII";
                clear_cases += clear ? 1 : 0;
                clear_right += clear && right ? 1 : 0;
                if (!right) {
                    // A wrong answer must say so: the truth is the runner-up and the doubt shows.
                    most_confident_miss = std::max(most_confident_miss, a.key.confidence);
                    CHECK(a.key.alternative == truth);
                    CHECK((a.key.relative_ambiguity || a.key.confidence <= 0.6));
                    UNSCOPED_INFO(p.name << " in " << truth.name() << " (texture " << static_cast<int>(texture)
                                         << ") read as " << key_of(a));
                }
                REQUIRE(a.bar_chords.size() == 4);
                for (std::size_t bar = 0; bar < 4; ++bar) {
                    ++bars;
                    const std::string want = expected_symbol(p.degrees[bar], tonic, truth);
                    if (a.bar_chords[bar] == want) {
                        ++chords_right;
                    } else {
                        UNSCOPED_INFO(p.name << " in " << truth.name() << " bar " << bar + 1 << ": " << want
                                             << " read as " << a.bar_chords[bar]);
                    }
                }
            }
        }
    }
    const double key_rate = static_cast<double>(clear_right) / clear_cases;
    const double chord_rate = static_cast<double>(chords_right) / bars;
    WARN("harmony accuracy: key (tonic + mode) " << key_right << "/" << cases << " overall, " << clear_right << "/"
                                                 << clear_cases << " on unambiguous progressions, "
                                                 << relative_slips << " relative-key slips; chords per bar "
                                                 << chords_right << "/" << bars << "; highest confidence on a wrong key "
                                                 << most_confident_miss);
    CHECK(key_rate == 1.0);
    CHECK(chord_rate >= 0.9);
}
