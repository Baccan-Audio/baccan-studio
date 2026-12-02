#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>

namespace baccan::core {

/// 4x-oversampled true-peak detector of one channel (ITU-R BS.1770-4 annex 2 style): a polyphase
/// interpolator made of a 49-tap Blackman-windowed sinc. Header only and allocation free, so the
/// loudness meter and the first-party meter device share it (also in their plugin builds).
class TruePeakDetector {
public:
    static constexpr std::size_t kPhases = 4;
    static constexpr std::size_t kTaps = 12; ///< input samples per phase

    TruePeakDetector() noexcept {
        // 49-tap sinc centred on tap 24 (phase 0 = the input sample itself, 6 samples late)
        for (std::size_t p = 0; p < kPhases; ++p) {
            for (std::size_t t = 0; t < kTaps; ++t) {
                const std::size_t i = p + kPhases * t; // 0..47 (+ tap 48 only exists for phase 0: dropped)
                const double x = (static_cast<double>(i) - 24.0) / 4.0;
                const double sinc = x == 0.0 ? 1.0 : std::sin(std::numbers::pi * x) / (std::numbers::pi * x);
                const double w = 0.42 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / 48.0) +
                                 0.08 * std::cos(4.0 * std::numbers::pi * static_cast<double>(i) / 48.0);
                fir_[p][t] = static_cast<float>(sinc * w);
            }
        }
    }

    /// Clears the input history.
    void reset() noexcept {
        history_.fill(0.0F);
        pos_ = 0;
    }

    /// Feeds one sample; returns the largest magnitude of the four interpolated values that end
    /// at it (linear, not dB).
    double push(float sample) noexcept {
        // The history is kept twice in a row, so x[n - t] is history_[pos_ + kTaps - t] without a
        // modulo per tap (the same values in the same order as before: results are unchanged).
        history_[pos_] = sample;
        history_[pos_ + kTaps] = sample;
        const float* newest = &history_[pos_ + kTaps];
        // Output phase p interpolates between the newest samples: y_p = sum_t x[n - t] * h[p + 4t]
        double best = 0.0;
        for (std::size_t p = 0; p < kPhases; ++p) {
            double acc = 0.0;
            for (std::size_t t = 0; t < kTaps; ++t) {
                acc += static_cast<double>(*(newest - t)) * static_cast<double>(fir_[p][t]);
            }
            best = std::max(best, std::fabs(acc));
        }
        pos_ = pos_ + 1U == kTaps ? 0U : pos_ + 1U;
        return best;
    }

private:
    std::array<std::array<float, kTaps>, kPhases> fir_{};
    std::array<float, 2 * kTaps> history_{}; ///< last input samples, twice
    std::size_t pos_ = 0;
};

} // namespace baccan::core
