// Baccan Tune - probabilistic YIN pitch tracker (Mauch & Dixon, 2014). Offline, deterministic.
#pragma once

#include "tune/types.hpp"

#include <cstddef>
#include <vector>

namespace baccan::tune {

struct PitchTrackerSettings {
    float min_hz = 50.0f;   ///< lowest pitch searched (voice / bass range)
    float max_hz = 1600.0f; ///< highest pitch searched
    float hop_seconds = 0.005f;
    float bin_cents = 10.0f;      ///< pitch resolution of the HMM states
    float reference_hz = 440.0f;  ///< A4 for the MIDI conversion
    float min_level_db = -60.0f;  ///< frames quieter than this (short-window RMS, dBFS) are unvoiced
    float max_glide_cents_per_second = 14000.0f; ///< fastest pitch movement the HMM follows (an octave in ~85 ms)
    float switch_probability = 0.01f; ///< per-frame voiced <-> unvoiced switch probability
    float unvoiced_bias = 1.0f;       ///< > 1 favours "unvoiced" (fewer false notes), < 1 favours "voiced"
    float threshold_prior_a = 2.0f;   ///< Beta prior of the YIN threshold: a = 2, b = 18 has mean 0.1
    float threshold_prior_b = 18.0f;
    float max_analysis_rate_hz = 22050.0f; ///< the signal is decimated towards this rate before the search
};

struct PitchTrackResult {
    double sample_rate = 0.0;
    double hop_seconds = 0.0; ///< actual hop (a whole number of samples)
    std::vector<PitchFrame> frames;
    bool cancelled = false;
};

class PitchTracker {
public:
    explicit PitchTracker(PitchTrackerSettings settings = {});
    [[nodiscard]] const PitchTrackerSettings& settings() const noexcept { return settings_; }

    /// Tracks the pitch of a mono buffer. The first frame is centred on sample 0, the last at or
    /// before the final sample. Returns no frames for an empty buffer or an invalid rate.
    [[nodiscard]] PitchTrackResult track(const float* mono, std::size_t frames, double sample_rate,
                                         const AnalysisHooks& hooks = {}) const;

private:
    PitchTrackerSettings settings_;
};

} // namespace baccan::tune
