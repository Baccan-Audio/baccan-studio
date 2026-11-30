// Baccan Tune - harmony voices (stage 5): extra parts made from the notes of a melody.
//
// A voice is a copy of the melody's `PitchEdit` whose notes are re-pitched by an interval, so the
// renderer, the preview and the export treat it like any other edit. Everything here is plain data
// and pure, deterministic functions (the random "choir" variation comes from a seed).
//
// Pitches are **heard** MIDI numbers (what playback sounds, varispeed transposition included) unless
// said otherwise; times are seconds of the source recording (see tune/edit.hpp).
#pragma once

#include "tune/edit.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace baccan::tune {

// ---- Intervals -----------------------------------------------------------------------------------

enum class IntervalKind : std::uint8_t {
    Diatonic = 0, ///< `amount` steps of a seven-note key (+2 = a third above, -4 = a fifth below)
    Semitones,    ///< `amount` semitones, the same under every note
};

struct HarmonyInterval {
    IntervalKind kind = IntervalKind::Diatonic;
    int amount = 2;

    /// Moves exactly as far as the melody does: semitone intervals, unisons and octaves.
    [[nodiscard]] bool is_parallel() const noexcept { return kind == IntervalKind::Semitones || amount % 7 == 0; }
    [[nodiscard]] int direction() const noexcept { return (amount > 0 ? 1 : 0) - (amount < 0 ? 1 : 0); }

    bool operator==(const HarmonyInterval&) const = default;
};

inline constexpr int kMaxDiatonicInterval = 14; ///< two octaves
inline constexpr int kMaxSemitoneInterval = 24;

[[nodiscard]] bool is_valid(const HarmonyInterval& interval) noexcept;
/// Diatonic intervals need a key with seven notes (major, the minors, the modes).
[[nodiscard]] bool is_seven_note(ScaleType type) noexcept;
/// "third_up", "octave_down", "unison", "+3st".
[[nodiscard]] std::string interval_slug(const HarmonyInterval& interval);
/// "Third above", "Octave below", "Unison", "+3 semitones".
[[nodiscard]] std::string interval_name(const HarmonyInterval& interval);
/// Reads a slug; "_above" / "_below", spaces, hyphens and capitals are accepted too.
[[nodiscard]] std::optional<HarmonyInterval> parse_interval(std::string_view text);

// ---- Pitch ---------------------------------------------------------------------------------------

/// The pitch a voice sings under (or over) a melody note heard at `lead`.
///
/// Parallel intervals keep the singer's own tuning: `lead` plus whole semitones (12 per octave).
/// Diatonic ones land exactly on a note of the key: `Scale::step()` from the key's note nearest to
/// `lead`, so a note outside the key is read as its neighbour in the key (the lower one on a tie).
[[nodiscard]] double harmony_pitch(double lead, const Scale& key, const HarmonyInterval& interval) noexcept;

/// Chord-aware choice for a diatonic voice. When the melody note is a note of the chord and `target`
/// is not, returns the chord note nearest to `target` that is at most two semitones from it, stays at
/// least a minor third from the melody on the same side, and is not in `taken` (other voices of the
/// same note). Equally near candidates: the one further from the melody. Otherwise `target`: passing
/// notes keep their parallel harmony. `chord_mask`: bit n = pitch class n (0 = no chord).
[[nodiscard]] int follow_chord(double lead, int target, std::uint16_t chord_mask,
                               std::span<const int> taken = {}) noexcept;

// ---- Voices --------------------------------------------------------------------------------------

/// A chord sounding over a stretch of the melody (output time, source seconds).
struct ChordRegion {
    double from_s = 0.0;
    double to_s = 0.0;
    std::uint16_t mask = 0; ///< heard pitch classes
};

struct HarmonyVoiceSettings {
    HarmonyInterval interval;
    float formant_cents = 0.0F; ///< added to every note's formant shift
    float timing_ms = 0.0F;     ///< each note edge moves at random, by at most this (heard time)
    float pitch_cents = 0.0F;   ///< each note is detuned at random, by at most this
};

struct HarmonyContext {
    Scale key{0, ScaleType::Major};
    double transpose = 0.0; ///< semitones playback adds to the source pitch (varispeed)
    double rate = 1.0;      ///< source seconds per heard second
    std::vector<ChordRegion> chords; ///< empty: no chord following
    std::uint64_t seed = 1;          ///< of the random timing and tuning
};

struct HarmonyVoiceEdit {
    PitchEdit edit;
    std::size_t chord_adjusted = 0; ///< notes moved off their diatonic pitch to fit a chord
};

/// One edit per entry of `voices`, made from `lead` (the melody's edit, so its corrections, timing,
/// vibrato, levels and mutes carry over). The result's scale is `context.key`.
[[nodiscard]] std::vector<HarmonyVoiceEdit> make_harmony_voices(const PitchEdit& lead, const HarmonyContext& context,
                                                                const std::vector<HarmonyVoiceSettings>& voices);

} // namespace baccan::tune
