// Baccan Tune - turns a pitch track (+ level) into notes. Offline, deterministic.
#pragma once

#include "tune/types.hpp"

#include <vector>

namespace baccan::tune {

struct NoteSegmenterSettings {
    float min_note_seconds = 0.06f;   ///< shorter pitched stretches are not notes
    float max_gap_seconds = 0.04f;    ///< unvoiced gaps up to this are bridged when the pitch continues
    float split_cents = 70.0f;        ///< a pitch step this large splits notes (long notes split at smaller steps)
    float merge_cents = 45.0f;        ///< neighbours closer than this are one note (hysteresis against split_cents)
    float smooth_seconds = 0.15f;     ///< moving average that removes vibrato before the notes are found
    float glide_cents_per_second = 300.0f; ///< steeper sustained movement is a slide, not a note
    float min_glide_seconds = 0.15f;  ///< slides this long are reported as a glide note, shorter ones are absorbed
    float energy_split_db = 9.0f;     ///< a level dip this deep between two peaks splits a note (re-articulation)
    float edge_extend_seconds = 0.04f; ///< how far a note may grow into the unvoiced frames around it (onset / release)
    float edge_level_db = 14.0f;      ///< ... while the level stays within this many dB of the note's median level
};

class NoteSegmenter {
public:
    explicit NoteSegmenter(NoteSegmenterSettings settings = {});
    [[nodiscard]] const NoteSegmenterSettings& settings() const noexcept { return settings_; }

    /// `hop_seconds` is the spacing of the frames (PitchTrackResult::hop_seconds).
    [[nodiscard]] std::vector<Note> segment(const std::vector<PitchFrame>& frames, double hop_seconds) const;

private:
    NoteSegmenterSettings settings_;
};

} // namespace baccan::tune
