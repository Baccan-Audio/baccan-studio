#include "audio/transport.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace baccan::audio {

void Transport::set_bpm(double bpm) noexcept {
    const double clamped = std::clamp(bpm, kMinBpm, kMaxBpm);
    bpm_.store(clamped, std::memory_order_release);
}

void Transport::set_sample_rate(double sample_rate) noexcept {
    if (sample_rate > 1000.0) {
        sample_rate_.store(sample_rate, std::memory_order_release);
    }
}

void Transport::set_time_signature(std::uint8_t numerator, std::uint8_t denominator) noexcept {
    if (numerator >= 1 && denominator >= 1) {
        time_sig_num_.store(numerator, std::memory_order_release);
        time_sig_den_.store(denominator, std::memory_order_release);
    }
}

void Transport::set_loop(bool enabled, double start_beats, double end_beats) noexcept {
    const double valid_start = std::max(0.0, start_beats);
    const double valid_end = std::max(valid_start + 0.25, end_beats);
    loop_start_beats_.store(valid_start, std::memory_order_release);
    loop_end_beats_.store(valid_end, std::memory_order_release);
    loop_enabled_.store(enabled, std::memory_order_release);
}

void Transport::stop_and_rewind() noexcept {
    playing_.store(false, std::memory_order_release);
    recording_.store(false, std::memory_order_release);
    sample_pos_.store(0, std::memory_order_release);
}

void Transport::advance(std::uint32_t nframes) noexcept {
    if (!playing_.load(std::memory_order_acquire)) {
        return;
    }
    std::uint64_t next_pos = sample_pos_.load(std::memory_order_relaxed) + nframes;
    if (loop_enabled_.load(std::memory_order_acquire)) {
        const std::uint64_t loop_end =
            beats_to_samples(loop_end_beats_.load(std::memory_order_relaxed));
        const std::uint64_t loop_start =
            beats_to_samples(loop_start_beats_.load(std::memory_order_relaxed));
        if (loop_end > loop_start && next_pos >= loop_end) {
            const std::uint64_t span = loop_end - loop_start;
            next_pos = loop_start + ((next_pos - loop_start) % span);
        }
    }
    sample_pos_.store(next_pos, std::memory_order_release);
}

double Transport::samples_to_beats(std::uint64_t samples) const noexcept {
    const double sr = sample_rate_.load(std::memory_order_acquire);
    const double current_bpm = bpm_.load(std::memory_order_acquire);
    if (sr <= 0.0) {
        return 0.0;
    }
    return (static_cast<double>(samples) / sr) * (current_bpm / 60.0);
}

std::uint64_t Transport::beats_to_samples(double beats) const noexcept {
    if (beats <= 0.0) {
        return 0;
    }
    const double sr = sample_rate_.load(std::memory_order_acquire);
    const double current_bpm = bpm_.load(std::memory_order_acquire);
    if (current_bpm <= 0.0) {
        return 0;
    }
    return static_cast<std::uint64_t>(std::llround((beats * 60.0 / current_bpm) * sr));
}

double Transport::beat_position() const noexcept {
    return samples_to_beats(sample_pos_.load(std::memory_order_acquire));
}

void Transport::format_bar_beat_tick(char* buf, std::size_t buf_size) const noexcept {
    if (buf == nullptr || buf_size == 0) {
        return;
    }
    const double beats = std::max(0.0, beat_position());
    const int beats_per_bar = std::max(1, static_cast<int>(time_sig_numerator()));
    const int total_whole_beats = static_cast<int>(std::floor(beats));
    const int bar = (total_whole_beats / beats_per_bar) + 1;
    const int beat_in_bar = (total_whole_beats % beats_per_bar) + 1;
    const double frac = beats - std::floor(beats);
    const int tick = std::clamp(static_cast<int>(frac * kTicksPerBeat), 0, kTicksPerBeat - 1);
    std::snprintf(buf, buf_size, "%d.%d.%03d", bar, beat_in_bar, tick);
}

} // namespace baccan::audio
