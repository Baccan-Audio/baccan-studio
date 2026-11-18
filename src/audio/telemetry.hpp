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
