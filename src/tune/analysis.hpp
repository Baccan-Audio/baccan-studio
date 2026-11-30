// Baccan Tune - analysis entry points: pitch track + note segmentation of a recorded buffer.
//
// Pure C++20 with no UI, audio-engine or platform dependency; meant to be called offline from a
// background thread (never from the audio thread - it allocates). Deterministic: the same input
// and settings always give the same result.
#pragma once

#include "tune/note_segmenter.hpp"
#include "tune/pitch_tracker.hpp"
#include "tune/types.hpp"

#include <cstddef>
#include <vector>

namespace baccan::tune {

struct AnalysisSettings {
    PitchTrackerSettings pitch;
    NoteSegmenterSettings notes;
};

struct AnalysisResult {
    double sample_rate = 0.0;
    double hop_seconds = 0.0;
    double duration_s = 0.0;
    std::vector<PitchFrame> frames; ///< one per hop, frame k is centred on k * hop_seconds
    std::vector<Note> notes;        ///< ordered by time, non-overlapping
    bool cancelled = false;         ///< true when the cancel hook fired; frames and notes are then empty
};

/// Analyses a mono float buffer.
[[nodiscard]] AnalysisResult analyze(const float* mono, std::size_t frames, double sample_rate,
                                     const AnalysisSettings& settings = {}, const AnalysisHooks& hooks = {});

/// Stereo clip: downmixes (L + R) / 2 and analyses.
[[nodiscard]] AnalysisResult analyze_stereo(const float* left, const float* right, std::size_t frames,
                                            double sample_rate, const AnalysisSettings& settings = {},
                                            const AnalysisHooks& hooks = {});

/// Interleaved clip with any channel count: averages the channels and analyses.
[[nodiscard]] AnalysisResult analyze_interleaved(const float* interleaved, std::size_t frames, int channels,
                                                 double sample_rate, const AnalysisSettings& settings = {},
                                                 const AnalysisHooks& hooks = {});

/// Averages the channels of an interleaved buffer into one mono buffer.
[[nodiscard]] std::vector<float> downmix_to_mono(const float* interleaved, std::size_t frames, int channels);

} // namespace baccan::tune
