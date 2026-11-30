// Baccan Tune - shared data types of the analysis library (pure C++20, no UI / audio-engine deps).
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace baccan::tune {

inline constexpr int kMaxPitchCandidates = 5;

/// One pYIN pitch candidate of a frame: frequency and probability mass (sums to <= 1 per frame).
struct PitchCandidate {
    float hz = 0.0f;
    float prob = 0.0f;
};

/// Analysis of one hop. `time_s` is the centre of the frame.
struct PitchFrame {
    double time_s = 0.0;
    float hz = 0.0f;          ///< smoothed best pitch (HMM / Viterbi); 0 when the frame is unvoiced
    float midi = 0.0f;        ///< 69 + 12 log2(hz / reference); 0 when unvoiced
    float voiced_prob = 0.0f; ///< pYIN probability that the frame is voiced (sum of the candidates)
    float rms_db = -120.0f;   ///< short-window level in dBFS
    bool voiced = false;
    std::uint8_t candidate_count = 0;
    std::array<PitchCandidate, kMaxPitchCandidates> candidates{}; ///< strongest first
};

/// A segmented note. Times are in seconds from the first sample of the analysed buffer.
struct Note {
    double start_s = 0.0;
    double end_s = 0.0;
    double pitch_midi = 0.0;        ///< median pitch, MIDI note number as float (60.0 = C4, 100 cents per unit)
    float deviation_cents = 0.0f;   ///< standard deviation of the frame pitch around the median (vibrato included)
    float drift_cents = 0.0f;       ///< net pitch change over the note (linear trend, vibrato excluded)
    float vibrato_rate_hz = 0.0f;   ///< 0 when no vibrato was found
    float vibrato_depth_cents = 0.0f; ///< peak deviation (half of peak-to-peak) in cents; 0 when none
    bool has_vibrato = false;
    bool is_glide = false;          ///< a slide that is one continuous movement (pitch_midi is its median)
    float level_db = -120.0f;       ///< mean short-window level of the note's frames
    float confidence = 0.0f;        ///< mean voiced probability of the note's frames
    std::uint32_t first_frame = 0;  ///< index of the first voiced frame of the note
    std::uint32_t last_frame = 0;   ///< index of the last voiced frame of the note (inclusive)

    [[nodiscard]] double duration_s() const noexcept { return end_s - start_s; }
    [[nodiscard]] double pitch_hz(double reference_hz = 440.0) const noexcept;
};

/// Cancellation and progress hooks for the (offline) analysis, so an editor can run it on a
/// background thread. Both are optional. `on_progress` is called from the analysing thread with a
/// non-decreasing value in [0, 1].
struct AnalysisHooks {
    const std::atomic<bool>* cancel = nullptr;
    std::function<void(float)> on_progress;

    [[nodiscard]] bool cancelled() const noexcept {
        return cancel != nullptr && cancel->load(std::memory_order_relaxed);
    }
    void report(float fraction) const {
        if (on_progress) on_progress(fraction < 0.0f ? 0.0f : (fraction > 1.0f ? 1.0f : fraction));
    }
};

} // namespace baccan::tune
