#pragma once

#include "core/spsc_queue.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>

namespace baccan::audio {

/// Plain value snapshot of stereo Peak/RMS levels (linear amplitude, 1.0 = 0 dBFS).
struct MeterSnapshot {
    float peak_l = 0.0F;
    float peak_r = 0.0F;
    float rms_l = 0.0F;
    float rms_r = 0.0F;
};

/// Atomic stereo Peak/RMS meter written by the RT thread and read by the UI (SPEC RT-6, UI-8).
class AtomicMeter {
public:
    AtomicMeter() noexcept = default;
    AtomicMeter(const AtomicMeter&) = delete;
    AtomicMeter& operator=(const AtomicMeter&) = delete;
    AtomicMeter(AtomicMeter&&) = delete;
    AtomicMeter& operator=(AtomicMeter&&) = delete;
    ~AtomicMeter() = default;

    /// RT thread: updates meter readings with smooth peak-hold decay.
    void update(float block_peak_l, float block_peak_r, float block_rms_l, float block_rms_r,
                float decay_factor = 0.92F) noexcept {
        const float prev_pl = peak_l_.load(std::memory_order_relaxed) * decay_factor;
        const float prev_pr = peak_r_.load(std::memory_order_relaxed) * decay_factor;
        const float prev_rl = rms_l_.load(std::memory_order_relaxed) * decay_factor;
        const float prev_rr = rms_r_.load(std::memory_order_relaxed) * decay_factor;

        peak_l_.store(std::max(block_peak_l, prev_pl), std::memory_order_relaxed);
        peak_r_.store(std::max(block_peak_r, prev_pr), std::memory_order_relaxed);
        rms_l_.store(std::max(block_rms_l, prev_rl), std::memory_order_relaxed);
        rms_r_.store(std::max(block_rms_r, prev_rr), std::memory_order_relaxed);
    }

    void reset() noexcept {
        peak_l_.store(0.0F, std::memory_order_relaxed);
        peak_r_.store(0.0F, std::memory_order_relaxed);
        rms_l_.store(0.0F, std::memory_order_relaxed);
        rms_r_.store(0.0F, std::memory_order_relaxed);
    }

    [[nodiscard]] MeterSnapshot snapshot() const noexcept {
        MeterSnapshot s;
        s.peak_l = peak_l_.load(std::memory_order_relaxed);
        s.peak_r = peak_r_.load(std::memory_order_relaxed);
        s.rms_l = rms_l_.load(std::memory_order_relaxed);
        s.rms_r = rms_r_.load(std::memory_order_relaxed);
        return s;
    }

private:
    std::atomic<float> peak_l_{0.0F};
    std::atomic<float> peak_r_{0.0F};
    std::atomic<float> rms_l_{0.0F};
    std::atomic<float> rms_r_{0.0F};
};

/// Plain value snapshot of per-strip loudness & 3-band spectral telemetry (M11 AI Layer 2).
struct StripAnalysisSnapshot {
    float lufs_momentary = -70.0F; ///< Approximate momentary LUFS (dB, [-70, +6])
    float true_peak_db = -70.0F;   ///< True peak level in dBFS/dBTP ([-70, +6])
    float band_low_db = -70.0F;    ///< Sub/Low band (< 250 Hz) RMS in dBFS
    float band_mid_db = -70.0F;    ///< Mid band (250 Hz .. 4000 Hz) RMS in dBFS
    float band_high_db = -70.0F;   ///< High/Air band (> 4000 Hz) RMS in dBFS
};

/// Lock-free atomic loudness & 3-band spectral analyzer written by the RT thread and read by MCP/UI.
class AtomicStripAnalyzer {
public:
    AtomicStripAnalyzer() noexcept = default;
    AtomicStripAnalyzer(const AtomicStripAnalyzer&) = delete;
    AtomicStripAnalyzer& operator=(const AtomicStripAnalyzer&) = delete;
    AtomicStripAnalyzer(AtomicStripAnalyzer&&) = delete;
    AtomicStripAnalyzer& operator=(AtomicStripAnalyzer&&) = delete;
    ~AtomicStripAnalyzer() = default;

    void update(float lufs_momentary, float true_peak_db, float band_low_db, float band_mid_db,
                float band_high_db) noexcept {
        lufs_momentary_.store(lufs_momentary, std::memory_order_relaxed);
        true_peak_db_.store(true_peak_db, std::memory_order_relaxed);
        band_low_db_.store(band_low_db, std::memory_order_relaxed);
        band_mid_db_.store(band_mid_db, std::memory_order_relaxed);
        band_high_db_.store(band_high_db, std::memory_order_relaxed);
    }

    void reset() noexcept {
        lufs_momentary_.store(-70.0F, std::memory_order_relaxed);
        true_peak_db_.store(-70.0F, std::memory_order_relaxed);
        band_low_db_.store(-70.0F, std::memory_order_relaxed);
        band_mid_db_.store(-70.0F, std::memory_order_relaxed);
        band_high_db_.store(-70.0F, std::memory_order_relaxed);
    }

    [[nodiscard]] StripAnalysisSnapshot snapshot() const noexcept {
        StripAnalysisSnapshot s;
        s.lufs_momentary = lufs_momentary_.load(std::memory_order_relaxed);
        s.true_peak_db = true_peak_db_.load(std::memory_order_relaxed);
        s.band_low_db = band_low_db_.load(std::memory_order_relaxed);
        s.band_mid_db = band_mid_db_.load(std::memory_order_relaxed);
        s.band_high_db = band_high_db_.load(std::memory_order_relaxed);
        return s;
    }

private:
    std::atomic<float> lufs_momentary_{-70.0F};
    std::atomic<float> true_peak_db_{-70.0F};
    std::atomic<float> band_low_db_{-70.0F};
    std::atomic<float> band_mid_db_{-70.0F};
    std::atomic<float> band_high_db_{-70.0F};
};

/// Stereo frame pushed into the master oscilloscope / monitor ring buffer.
struct StereoFrame {
    float left = 0.0F;
    float right = 0.0F;
};

/// Engine-wide Audio → UI telemetry (SPEC RT-6, UI-3).
struct EngineTelemetry {
    std::atomic<bool> backend_running{false};
    std::atomic<bool> jack_connected{false};
    std::atomic<std::uint32_t> sample_rate{48000};
    std::atomic<std::uint32_t> buffer_size{1024};
    std::atomic<std::uint32_t> xrun_count{0};
    std::atomic<float> cpu_load_percent{0.0F};
    std::atomic<std::uint64_t> callbacks_processed{0};

    /// Lock-free ring buffer of downsampled stereo output frames for UI visualizers.
    core::SpscQueue<StereoFrame, 2048> scope_queue;
};

} // namespace baccan::audio
