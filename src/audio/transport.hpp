#pragma once

#include "core/tempo_map.hpp"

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

    /// Tempo map used by the **main-thread** conversions below (UI, offline setup). The audio
    /// thread never reads it: it uses the map of the active `GraphPlan` through the overloads that
    /// take a `TempoMap` (D-017). Main thread only.
    void set_tempo_map(core::TempoMap map) { ui_map_ = std::move(map); }
    [[nodiscard]] const core::TempoMap& tempo_map() const noexcept { return ui_map_; }
    /// Convenience (tests): a constant tempo, clamped to [kMinBpm, kMaxBpm]. Main thread only.
    void set_bpm(double bpm) noexcept;
    /// Tempo at beat 0 of the main-thread map.
    [[nodiscard]] double bpm() const noexcept { return ui_map_.base_bpm(); }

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

    /// Called by the RT thread once per audio block with the active plan's tempo map. Advances the
    /// sample position when playing (loop wrap included).
    void advance(std::uint32_t nframes, const core::TempoMap& map) noexcept;

    /// Main-thread / offline convenience: advances with the main-thread map. The audio thread must
    /// use the overload above.
    void advance(std::uint32_t nframes) noexcept { advance(nframes, ui_map_); }

    // ---- Conversions. The overloads with a `map` are RT-safe (pass the active plan's map); the
    // ---- ones without use the main-thread map and must not be called from the audio thread.
    /// Current playhead position in quarter-note beats.
    [[nodiscard]] double beat_position(const core::TempoMap& map) const noexcept;
    [[nodiscard]] double beat_position() const noexcept { return beat_position(ui_map_); }
    /// Converts a beat position to samples at the sample rate.
    [[nodiscard]] std::uint64_t beats_to_samples(double beats, const core::TempoMap& map) const noexcept;
    [[nodiscard]] std::uint64_t beats_to_samples(double beats) const noexcept {
        return beats_to_samples(beats, ui_map_);
    }
    /// Converts a sample count to quarter-note beats.
    [[nodiscard]] double samples_to_beats(std::uint64_t samples, const core::TempoMap& map) const noexcept;
    [[nodiscard]] double samples_to_beats(std::uint64_t samples) const noexcept {
        return samples_to_beats(samples, ui_map_);
    }

    /// Formats the current position as "bar.beat.tick" (1-based bar & beat, 0..959 tick) without
    /// heap allocation.
    void format_bar_beat_tick(char* buf, std::size_t buf_size) const noexcept;

private:
    std::atomic<bool> playing_{false};
    std::atomic<bool> recording_{false};
    std::atomic<bool> metronome_enabled_{false};
    core::TempoMap ui_map_{kDefaultBpm};
    std::atomic<double> sample_rate_{kDefaultSampleRate};
    std::atomic<std::uint64_t> sample_pos_{0};
    std::atomic<std::uint8_t> time_sig_num_{4};
    std::atomic<std::uint8_t> time_sig_den_{4};
    std::atomic<bool> loop_enabled_{false};
    std::atomic<double> loop_start_beats_{0.0};
    std::atomic<double> loop_end_beats_{16.0};
};

} // namespace baccan::audio
