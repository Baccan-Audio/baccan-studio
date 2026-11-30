// Pitch-accuracy helpers shared by the Baccan Tune tests and the report tool.
#pragma once

#include "signal_gen.hpp"
#include "tune/analysis.hpp"

#include <algorithm>
#include <cmath>
#include <functional>

namespace baccan::tune::testing {

struct FrameStat {
    double mean = 0, max_abs = 0, rms = 0;
    double voiced_fraction = 0;
    std::size_t voiced = 0, total = 0;
};

/// Error (cents) of the tracked pitch against `truth_hz(t)` over the frames centred in [from_s, to_s].
inline FrameStat frame_error(const AnalysisResult& r, const std::function<double(double)>& truth_hz, double from_s,
                             double to_s) {
    FrameStat s;
    double sum = 0, sum2 = 0;
    for (const PitchFrame& f : r.frames) {
        if (f.time_s < from_s || f.time_s > to_s) continue;
        ++s.total;
        if (!f.voiced) continue;
        ++s.voiced;
        const double e = cents_between(f.hz, truth_hz(f.time_s));
        sum += e;
        sum2 += e * e;
        s.max_abs = std::max(s.max_abs, std::abs(e));
    }
    s.voiced_fraction = s.total ? static_cast<double>(s.voiced) / static_cast<double>(s.total) : 0.0;
    if (s.voiced) {
        s.mean = sum / static_cast<double>(s.voiced);
        s.rms = std::sqrt(sum2 / static_cast<double>(s.voiced));
    }
    return s;
}

/// Fraction of frames in [from_s, to_s] the tracker called voiced.
inline double voiced_fraction(const AnalysisResult& r, double from_s, double to_s) {
    std::size_t total = 0, voiced = 0;
    for (const PitchFrame& f : r.frames) {
        if (f.time_s < from_s || f.time_s > to_s) continue;
        ++total;
        if (f.voiced) ++voiced;
    }
    return total ? static_cast<double>(voiced) / static_cast<double>(total) : 0.0;
}

} // namespace baccan::tune::testing
