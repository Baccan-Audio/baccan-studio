#include "audio/transport.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace baccan::audio {

void Transport::set_bpm(double bpm) noexcept {
    ui_map_ = core::TempoMap(std::clamp(bpm, kMinBpm, kMaxBpm));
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

void Transport::advance(std::uint32_t nframes, const core::TempoMap& map) noexcept {
    if (!playing_.load(std::memory_order_acquire)) {
        return;
    }
    std::uint64_t next_pos = sample_pos_.load(std::memory_order_relaxed) + nframes;
    if (loop_enabled_.load(std::memory_order_acquire)) {
        const double sr = sample_rate_.load(std::memory_order_acquire);
        const std::uint64_t loop_end =
            map.samples_at(loop_end_beats_.load(std::memory_order_relaxed), sr);
        const std::uint64_t loop_start =
            map.samples_at(loop_start_beats_.load(std::memory_order_relaxed), sr);
        if (loop_end > loop_start && next_pos >= loop_end) {
            const std::uint64_t span = loop_end - loop_start;
            next_pos = loop_start + ((next_pos - loop_start) % span);
        }
    }
    sample_pos_.store(next_pos, std::memory_order_release);
}

double Transport::samples_to_beats(std::uint64_t samples, const core::TempoMap& map) const noexcept {
    return map.beat_at_samples(samples, sample_rate_.load(std::memory_order_acquire));
}

std::uint64_t Transport::beats_to_samples(double beats, const core::TempoMap& map) const noexcept {
    return map.samples_at(beats, sample_rate_.load(std::memory_order_acquire));
}

double Transport::beat_position(const core::TempoMap& map) const noexcept {
    return samples_to_beats(sample_pos_.load(std::memory_order_acquire), map);
}

void Transport::format_bar_beat_tick(char* buf, std::size_t buf_size) const noexcept {
    if (buf == nullptr || buf_size == 0) {
        return;
    }
    // Main thread (display): bars follow the signature changes of the map; a beat is the
    // denominator's note value (4/4: quarter, 6/8: eighth); ticks are 1/960 of a beat.
    const double beats = std::max(0.0, beat_position());
    const auto pos = ui_map_.bar_at(beats);
    const double beat_units = 4.0 / static_cast<double>(std::max<std::uint8_t>(1, pos.den));
    const double in_bar = pos.beat_in_bar / beat_units;
    const int beat_in_bar = static_cast<int>(std::floor(in_bar + 1e-9));
    const double frac = std::max(0.0, in_bar - std::floor(in_bar + 1e-9));
    const int tick = std::clamp(static_cast<int>(frac * kTicksPerBeat), 0, kTicksPerBeat - 1);
    std::snprintf(buf, buf_size, "%d.%d.%03d", pos.bar, beat_in_bar + 1, tick);
}

} // namespace baccan::audio
