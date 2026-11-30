// Symbolic harmony analysis of MIDI notes: key + mode and one chord per bar (or half bar).
//
// Pure C++20 with no UI, audio-engine or model dependency. It allocates, so it must never be called
// from the audio thread. Deterministic: the same notes always give the same result.
//
// Method (no machine learning):
//  - key: duration-weighted pitch-class histogram correlated (Pearson) with the Krumhansl-Kessler
//    major / minor profiles, plus "tonic evidence" (how the material starts, ends and what sits in
//    the bass) which is what separates a minor key from its relative major;
//  - chords: per bar, template matching of triads (maj, min, dim, sus2, sus4) and sevenths (maj7,
//    min7, dom7, half-diminished, diminished) against the duration-weighted pitch classes of the
//    bar, the lowest note breaking ties and the detected key acting as a weak prior.
//
// The result is a suggestion. Whenever the evidence is thin it says so (`confidence`, `reason`,
// `relative_ambiguity`) and reports no key at all rather than inventing one.
#pragma once

#include "core/project_model.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace baccan::core {

enum class KeyMode : std::uint8_t { Major, Minor };

/// A major or minor key. `tonic_pc` is the pitch class of the tonic (0 = C ... 11 = B).
struct MusicalKey {
    int tonic_pc = 0;
    KeyMode mode = KeyMode::Major;

    /// "D minor", "Bb major", "F# minor".
    [[nodiscard]] std::string name() const;
    /// Note name of the tonic alone ("Bb").
    [[nodiscard]] std::string tonic_name() const;
    /// Same pitch collection, other mode (D minor <-> F major).
    [[nodiscard]] MusicalKey relative() const noexcept;

    bool operator==(const MusicalKey&) const = default;
};

struct KeyEstimate {
    std::optional<MusicalKey> key; ///< empty: not enough evidence for any key (see `reason`)
    double confidence = 0.0;       ///< 0..1, 0 when `key` is empty
    /// The runner-up. When the relative major / minor is nearly as likely it is the one reported
    /// here and `relative_ambiguity` is set.
    std::optional<MusicalKey> alternative;
    bool relative_ambiguity = false;
    double margin = 0.0;      ///< score difference between `key` and `alternative`
    double correlation = 0.0; ///< Pearson correlation of the histogram with the winning profile
    std::string reason;       ///< why there is no key, or why the confidence is low; else empty
};

enum class ChordQuality : std::uint8_t {
    Major,
    Minor,
    Diminished,
    Sus2,
    Sus4,
    Major7,
    Minor7,
    Dominant7,
    HalfDiminished7,
    Diminished7,
};

/// "maj", "min", "dim", "sus2", "sus4", "maj7", "min7", "7", "m7b5", "dim7".
[[nodiscard]] const char* chord_quality_id(ChordQuality quality) noexcept;

struct ChordSpan {
    double start_beat = 0.0;   ///< in the same beat timeline as the input notes
    double length_beats = 0.0;
    int bar = 0;               ///< index into the analysed bars of the bar the span starts in
    bool no_chord = false;     ///< silence or too little to name a chord (symbol "N.C.")
    int root_pc = 0;
    ChordQuality quality = ChordQuality::Major;
    std::string root;          ///< spelled for the key ("Bb")
    std::string symbol;        ///< "Dm", "Bb", "F", "Cmaj7", "N.C."
    std::string roman;         ///< relative to the key ("i", "VI", "V7"); empty without a key
    double confidence = 0.0;   ///< 0..1
    bool implied = false;      ///< fewer than three notes sounded: harmony implied by a melody
};

/// One bar to analyse. `split_beats` is the offset from the bar start where a harmony change inside
/// the bar may be reported (the half bar); 0 = the bar is never split.
struct HarmonyBar {
    double start_beat = 0.0;
    double length_beats = 4.0;
    double split_beats = 2.0;
};

struct HarmonyOptions {
    /// Below either limit no key is reported at all.
    int min_notes = 6;
    int min_pitch_classes = 4;
    /// Below this many notes a key is reported but flagged as a guess.
    int comfortable_notes = 16;
    /// Shortest stretch that can count as its own key (0 = never look for a key change).
    int min_section_bars = 4;
    /// A split bar needs both halves to be complete chords (see the .cpp); false = one per bar.
    bool allow_half_bars = true;
    /// Safety limit for hostile project data.
    std::size_t max_bars = 4096;
};

/// A stretch of bars in one key, reported only when the key changes inside the material.
struct KeySection {
    int first_bar = 0; ///< index into the analysed bars
    int bar_count = 0;
    MusicalKey key;
    bool operator==(const KeySection&) const = default;
};

struct HarmonyAnalysis {
    /// With a key change (`key_sections`) this is the key of the FIRST section, with the second as
    /// alternative; chord spelling and roman numerals follow it throughout.
    KeyEstimate key;
    /// Empty, or two sections: at most one key change is located (the clearest one; at least
    /// `HarmonyOptions::min_section_bars` bars on each side, scales that really differ).
    std::vector<KeySection> key_sections;
    /// Consecutive equal chords are merged, so a span may cover several bars.
    std::vector<ChordSpan> chords;
    /// One entry per analysed bar: "Dm", "N.C.", or "C Am" for a split bar.
    std::vector<std::string> bar_chords;
    std::vector<std::string> bar_romans; ///< same layout; empty strings without a key
    std::string progression;             ///< "Dm | Dm | Bb | F"
    std::string roman_progression;       ///< "i | i | VI | III" (empty without a key)
    int note_count = 0;                  ///< notes that sound inside the analysed bars
    int distinct_pitch_classes = 0;
    bool monophonic = false;             ///< never two notes at once (apart from small overlaps)
    double chord_confidence = 0.0;       ///< duration-weighted mean over the spans with a chord
};

/// Analyses `notes` against explicit bars (the form to use with a time-signature map). The notes
/// and the bars share one beat timeline: `MidiNote::start_beat` is absolute here, not
/// clip-relative. Bars must be sorted and non-overlapping. Non-finite or empty notes are ignored.
[[nodiscard]] HarmonyAnalysis analyze_harmony(std::span<const MidiNote> notes, std::span<const HarmonyBar> bars,
                                              const HarmonyOptions& options = {});

/// Convenience form: equal bars of `beats_per_bar` quarter notes starting at beat 0 (a single
/// clip's notes), as many as needed to cover the last note.
[[nodiscard]] HarmonyAnalysis analyze_harmony(std::span<const MidiNote> notes, double beats_per_bar,
                                              const HarmonyOptions& options = {});

/// Half-bar split point of a `num`/`den` bar in quarter notes (0 for odd meters such as 3/4).
[[nodiscard]] double harmony_split_beats(int num, int den) noexcept;

/// Note name of a pitch class spelled for `key` (mixed sharps / flats when there is no key).
[[nodiscard]] std::string spell_pitch_class(int pitch_class, const std::optional<MusicalKey>& key);

} // namespace baccan::core
