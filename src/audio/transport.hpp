#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace baccan::audio {

/// Lock-free atomic transport state shared between the RT audio thread and UI/MCP (SPEC §6.5 TP-1).
class Transport {
public:
    static constexpr double kMinBpm = 20.0;
    static constexpr double kMaxBpm = 999.0;
    static constexpr double kDefaultBpm = 120.0;
    static constexpr double kDefaultSampleRate = 48000.0;
    static constexpr int kTicksPerBeat = 960;

    Transport() noexcept = default;
    Transport(const Transport&) = delete;
    Transport& operator=(const Transport&) = delete;
    Transport(Transport&&) = delete;
    Transport& operator=(Transport&&) = delete;
    ~Transport() = default;

    void set_playing(bool playing) noexcept { playing_.store(playing, std::memory_order_release); }
    [[nodiscard]] bool is_playing() const noexcept {
        return playing_.load(std::memory_order_acquire);
    }

    void set_recording(bool recording) noexcept {
        recording_.store(recording, std::memory_order_release);
    }
    [[nodiscard]] bool is_recording() const noexcept {
        return recording_.load(std::memory_order_acquire);
    }

    void set_bpm(double bpm) noexcept;
    [[nodiscard]] double bpm() const noexcept { return bpm_.load(std::memory_order_acquire); }

    void set_sample_rate(double sample_rate) noexcept;
    [[nodiscard]] double sample_rate() const noexcept {
        return sample_rate_.load(std::memory_order_acquire);
    }

    void set_sample_position(std::uint64_t samples) noexcept {
        sample_pos_.store(samples, std::memory_order_release);
    }
    [[nodiscard]] std::uint64_t sample_position() const noexcept {
        return sample_pos_.load(std::memory_order_acquire);
    }

    void set_time_signature(std::uint8_t numerator, std::uint8_t denominator) noexcept;
    [[nodiscard]] std::uint8_t time_sig_numerator() const noexcept {
        return time_sig_num_.load(std::memory_order_acquire);
    }
    [[nodiscard]] std::uint8_t time_sig_denominator() const noexcept {
        return time_sig_den_.load(std::memory_order_acquire);
    }

    void set_loop(bool enabled, double start_beats, double end_beats) noexcept;
    [[nodiscard]] bool loop_enabled() const noexcept {
        return loop_enabled_.load(std::memory_order_acquire);
    }
    [[nodiscard]] double loop_start_beats() const noexcept {
        return loop_start_beats_.load(std::memory_order_acquire);
    }
    [[nodiscard]] double loop_end_beats() const noexcept {
        return loop_end_beats_.load(std::memory_order_acquire);
    }

    void set_metronome_enabled(bool enabled) noexcept {
        metronome_enabled_.store(enabled, std::memory_order_release);
    }
    [[nodiscard]] bool metronome_enabled() const noexcept {
        return metronome_enabled_.load(std::memory_order_acquire);
    }

    /// Stops playback/recording and rewinds to sample 0.
    void stop_and_rewind() noexcept;

    /// Called by the RT thread once per audio block. Advances sample position when playing.
    void advance(std::uint32_t nframes) noexcept;

    /// Current playhead position in quarter-note beats.
    [[nodiscard]] double beat_position() const noexcept;

    /// Converts a beat position to samples at the current BPM and sample rate.
    [[nodiscard]] std::uint64_t beats_to_samples(double beats) const noexcept;

    /// Converts a sample count to quarter-note beats at the current BPM and sample rate.
    [[nodiscard]] double samples_to_beats(std::uint64_t samples) const noexcept;

    /// Formats the current position as "bar.beat.tick" (1-based bar & beat, 0..959 tick) without
    /// heap allocation.
    void format_bar_beat_tick(char* buf, std::size_t buf_size) const noexcept;

private:
    std::atomic<bool> playing_{false};
    std::atomic<bool> recording_{false};
    std::atomic<bool> metronome_enabled_{false};
    std::atomic<double> bpm_{kDefaultBpm};
    std::atomic<double> sample_rate_{kDefaultSampleRate};
    std::atomic<std::uint64_t> sample_pos_{0};
    std::atomic<std::uint8_t> time_sig_num_{4};
    std::atomic<std::uint8_t> time_sig_den_{4};
    std::atomic<bool> loop_enabled_{false};
    std::atomic<double> loop_start_beats_{0.0};
    std::atomic<double> loop_end_beats_{16.0};
};

} // namespace baccan::audio
