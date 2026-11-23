#pragma once

#include "core/loudness.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace baccan::audio {

/// Master output analysis for the Loudness & Spectrum panel and the MCP (M24 stage 5).
///
/// The audio thread only copies each block of the Master output into a wait-free stereo ring
/// (`push_rt`, no locks, no allocation); everything else - K-weighting, gating, FFT - runs when the
/// main thread calls `pump()`. If the main thread falls behind by more than the ring holds, the
/// oldest audio is dropped (and counted), never the audio thread blocked.
class MasterAnalysis {
public:
    static constexpr std::size_t kRingFrames = 1U << 17; ///< ~2.7 s at 48 kHz
    static constexpr std::size_t kFftSize = 4096;
    static constexpr std::size_t kBands = 64; ///< log-spaced spectrum bars, 20 Hz .. 20 kHz

    explicit MasterAnalysis(double sample_rate = 48000.0);

    /// RT thread (single producer): publishes `frames` stereo samples.
    void push_rt(const float* left, const float* right, std::uint32_t frames) noexcept;

    /// Main thread (single consumer): drains the ring into the loudness meter and the spectrum.
    void pump();

    /// Main thread: clears the loudness measurement (the integrated value restarts).
    void reset_loudness();
    void set_sample_rate(double sample_rate);

    [[nodiscard]] const core::LoudnessMeter& loudness() const noexcept { return meter_; }
    /// Spectrum of the latest `kFftSize` frames (mono sum, Hann window) in dBFS per band; values
    /// below -120 are clamped. `band_frequency(i)` is the centre of band `i`.
    [[nodiscard]] const std::array<float, kBands>& spectrum_db() const noexcept { return spectrum_; }
    [[nodiscard]] static double band_frequency(std::size_t band) noexcept;
    /// Frames the main thread did not read in time (dropped), since construction.
    [[nodiscard]] std::uint64_t dropped_frames() const noexcept { return dropped_; }

private:
    void update_spectrum();

    double sample_rate_;

    std::array<float, kRingFrames> ring_l_{};
    std::array<float, kRingFrames> ring_r_{};
    std::atomic<std::uint64_t> written_{0}; ///< total frames published by the audio thread
    std::uint64_t read_ = 0;                ///< total frames consumed (main thread only)
    std::uint64_t dropped_ = 0;

    core::LoudnessMeter meter_;
    std::array<float, kFftSize> tail_{};    ///< latest mono frames, oldest first
    std::size_t tail_valid_ = 0;
    std::array<float, kBands> spectrum_{};
    std::vector<float> scratch_l_;
    std::vector<float> scratch_r_;
};

} // namespace baccan::audio
