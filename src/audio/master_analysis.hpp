#pragma once

#include "core/loudness.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

namespace baccan::audio {

/// Master output analysis for the Loudness & Spectrum panel and the MCP (M24 stage 5).
///
/// The audio thread only copies each block of the Master output into a wait-free stereo ring
/// (`push_rt`, no locks, no allocation); everything else - K-weighting, gating, FFT - runs in
/// `pump()`. With `start_worker()` (the application window) a background thread pumps about 30
/// times a second and publishes `results()` lock-free, so the UI thread never does the DSP;
/// without it (tests, the headless MCP server) the caller pumps. If the consumer falls behind by
/// more than the ring holds, the oldest audio is dropped (and counted), never the audio thread
/// blocked.
class MasterAnalysis {
public:
    static constexpr std::size_t kRingFrames = 1U << 17; ///< ~2.7 s at 48 kHz
    static constexpr std::size_t kFftSize = 4096;
    static constexpr std::size_t kBands = 64; ///< log-spaced spectrum bars, 20 Hz .. 20 kHz

    /// What the analysis measured, as of the latest pump.
    struct Results {
        double momentary = 0.0;      ///< LUFS (-inf when silent)
        double short_term = 0.0;     ///< LUFS
        double integrated = 0.0;     ///< LUFS
        double loudness_range = 0.0; ///< LU
        double true_peak_db = 0.0;   ///< dBTP
        double sample_peak_db = 0.0; ///< dBFS
        /// Spectrum of the latest `kFftSize` frames (mono sum, Hann window) in dBFS per band;
        /// values below -120 are clamped. `band_frequency(i)` is the centre of band `i`.
        std::array<float, kBands> spectrum_db{};
        std::uint64_t dropped_frames = 0;
    };

    explicit MasterAnalysis(double sample_rate = 48000.0);
    ~MasterAnalysis();
    MasterAnalysis(const MasterAnalysis&) = delete;
    MasterAnalysis& operator=(const MasterAnalysis&) = delete;
    MasterAnalysis(MasterAnalysis&&) = delete;
    MasterAnalysis& operator=(MasterAnalysis&&) = delete;

    /// RT thread (single producer): publishes `frames` stereo samples.
    void push_rt(const float* left, const float* right, std::uint32_t frames) noexcept;

    /// Starts the background analysis thread (idempotent). From then on `pump()` does nothing.
    void start_worker();
    /// Stops it (also done by the destructor).
    void stop_worker();
    [[nodiscard]] bool worker_running() const noexcept { return worker_.joinable(); }

    /// Without the worker: drains the ring into the loudness meter and the spectrum, then
    /// publishes `results()`. With the worker running: does nothing.
    void pump();

    /// Any thread: clears the loudness measurement (the integrated value restarts).
    void reset_loudness();
    /// Any thread: the rate of the audio that `push_rt` publishes.
    void set_sample_rate(double sample_rate);
    [[nodiscard]] double sample_rate() const noexcept { return requested_rate_.load(std::memory_order_relaxed); }

    /// Any thread: the latest published measurement (lock-free).
    [[nodiscard]] Results results() const noexcept;

    /// The meter itself, for the consumer thread only (tests, or without the worker).
    [[nodiscard]] const core::LoudnessMeter& loudness() const noexcept { return meter_; }
    /// The spectrum, for the consumer thread only (tests, or without the worker).
    [[nodiscard]] const std::array<float, kBands>& spectrum_db() const noexcept { return spectrum_; }
    [[nodiscard]] static double band_frequency(std::size_t band) noexcept;
    /// Frames the consumer did not read in time (dropped), since construction.
    [[nodiscard]] std::uint64_t dropped_frames() const noexcept { return dropped_; }

private:
    void pump_now();
    void update_spectrum();
    void apply_requests();
    void publish();

    double sample_rate_;

    std::array<float, kRingFrames> ring_l_{};
    std::array<float, kRingFrames> ring_r_{};
    std::atomic<std::uint64_t> written_{0}; ///< total frames published by the audio thread
    std::uint64_t read_ = 0;                ///< total frames consumed (consumer only)
    std::uint64_t dropped_ = 0;

    core::LoudnessMeter meter_;
    std::array<float, kFftSize> tail_{};    ///< latest mono frames, circular (oldest at tail_pos_)
    std::size_t tail_pos_ = 0;              ///< next write position in `tail_`
    std::size_t tail_valid_ = 0;
    bool tail_changed_ = false;             ///< new frames since the last spectrum
    std::array<float, kBands> spectrum_{};
    std::vector<float> scratch_l_;
    std::vector<float> scratch_r_;
    std::vector<double> window_;            ///< Hann window, computed once
    double window_sum_ = 0.0;
    std::vector<double> fft_re_;            ///< FFT work buffers, allocated once
    std::vector<double> fft_im_;

    // Requests from other threads, applied by the consumer before it pumps.
    std::atomic<bool> reset_requested_{false};
    std::atomic<double> requested_rate_;

    // Published results: a sequence lock over atomic fields (one writer, any number of
    // readers, no locks; a reader retries while the writer is mid-update).
    std::atomic<std::uint32_t> seq_{0};
    std::array<std::atomic<double>, 6> pub_values_{};
    std::array<std::atomic<float>, kBands> pub_spectrum_{};
    std::atomic<std::uint64_t> pub_dropped_{0};

    std::jthread worker_;
};

} // namespace baccan::audio
