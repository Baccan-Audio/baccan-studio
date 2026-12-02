#pragma once

#include "core/true_peak.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace baccan::core {

/// ITU-R BS.1770-4 / EBU R 128 loudness measurement of a stereo signal (non-real-time: allocates).
///
/// K-weighting (pre-filter + RLB high-pass, coefficients derived for any sample rate), 400 ms
/// momentary and 3 s short-term windows updated every 100 ms, gated integrated loudness (absolute
/// gate -70 LUFS, relative gate -10 LU), loudness range per EBU Tech 3342 (-20 LU gate, 10th to 95th
/// percentile of the short-term values taken every second), sample peak and 4x-oversampled true peak.
/// Validated against EBU Tech 3341 / 3342 style signals in `tests/core/test_loudness.cpp`.
class LoudnessMeter {
public:
    explicit LoudnessMeter(double sample_rate = 48000.0);

    /// Clears every measurement (keeps the sample rate).
    void reset();
    /// Changes the sample rate (and resets).
    void set_sample_rate(double sample_rate);
    [[nodiscard]] double sample_rate() const noexcept { return sample_rate_; }

    /// Feeds `frames` stereo samples (any block size).
    void process(const float* left, const float* right, std::size_t frames);

    /// LUFS of the last 400 ms / 3 s (the latest complete 100 ms step); -infinity until enough audio.
    [[nodiscard]] double momentary() const noexcept;
    [[nodiscard]] double short_term() const noexcept;
    /// Gated programme loudness since the last reset (-infinity while nothing passes the gates).
    [[nodiscard]] double integrated() const;
    /// Loudness range in LU (0 until two short-term values exist).
    [[nodiscard]] double loudness_range() const;
    /// Highest absolute sample / 4x-oversampled value since the last reset, in dBFS / dBTP.
    [[nodiscard]] double sample_peak_db() const noexcept { return to_db(sample_peak_); }
    [[nodiscard]] double true_peak_db() const noexcept { return to_db(true_peak_); }
    /// Off: no true peak (it costs most of the time); `true_peak_db()` then stays at -infinity.
    void set_true_peak_enabled(bool on) noexcept { true_peak_enabled_ = on; }

    /// Loudness of a mean-square value (sum over both channels): -0.691 + 10 log10(z).
    [[nodiscard]] static double loudness_of(double mean_square_sum) noexcept;

private:
    struct Biquad {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
        double z1 = 0.0, z2 = 0.0;
        double process(double x) noexcept {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };
    struct Channel {
        Biquad pre;
        Biquad rlb;
        TruePeakDetector true_peak;
    };

    [[nodiscard]] static double to_db(double linear) noexcept;
    void design_filters();
    void end_of_step();          ///< a 100 ms step finished

    double sample_rate_;
    std::size_t step_frames_ = 4800;
    std::array<Channel, 2> ch_{};

    std::size_t step_fill_ = 0;
    double step_energy_ = 0.0;           ///< sum of K-weighted squares of both channels in this step
    std::vector<double> steps_;          ///< energy per 100 ms step, most recent last (last 30 kept)
    std::size_t total_steps_ = 0;
    std::vector<double> gating_blocks_;  ///< mean square (sum of channels) of every 400 ms block
    std::vector<double> short_term_;     ///< mean square of the 3 s window, one per second
    double sample_peak_ = 0.0;
    double true_peak_ = 0.0;
    bool true_peak_enabled_ = true;
};

} // namespace baccan::core
