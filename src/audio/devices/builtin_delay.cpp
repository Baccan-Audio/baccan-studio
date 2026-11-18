#include "audio/devices/builtin_delay.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>

namespace baccan::audio {

namespace {

constexpr std::array<ParamInfo, BuiltinDelay::ParamCount> kDelayParams{{
    {BuiltinDelay::Time, "Time", "ms", 0.35F},        // ~250 ms
    {BuiltinDelay::Feedback, "Feedback", "%", 0.42F}, // ~40 %
    {BuiltinDelay::HighCut, "High-Cut", "Hz", 0.65F}, // ~4.8 kHz
    {BuiltinDelay::Mix, "Mix", "%", 0.35F},           // 35 % (100 % on Aux)
}};

float map_delay_ms(float norm) noexcept {
    const float n = std::clamp(norm, 0.0F, 1.0F);
    return 10.0F + 1990.0F * (n * n);
}

float map_feedback(float norm) noexcept {
    return std::clamp(norm, 0.0F, 1.0F) * 0.95F;
}

float map_highcut_hz(float norm) noexcept {
    return 500.0F * std::pow(32.0F, std::clamp(norm, 0.0F, 1.0F));
}

} // namespace

BuiltinDelay::BuiltinDelay(bool default_full_wet)
    : buf_l_(kMaxDelaySamples, 0.0F)
    , buf_r_(kMaxDelaySamples, 0.0F) {
    for (std::uint32_t i = 0; i < ParamCount; ++i) {
        params_[i].store(kDelayParams[i].default_normalized, std::memory_order_relaxed);
    }
    if (default_full_wet) {
        params_[Mix].store(1.0F, std::memory_order_relaxed);
    }
    activate(48000.0, 1024);
}

void BuiltinDelay::activate(double sample_rate, std::uint32_t /*max_frames*/) noexcept {
    sample_rate_ = sample_rate > 1000.0 ? sample_rate : 48000.0;
    time_smoother_.set_sample_rate(sample_rate_, 25.0F);
    fb_smoother_.set_sample_rate(sample_rate_, 8.0F);
    mix_smoother_.set_sample_rate(sample_rate_, 8.0F);

    time_smoother_.reset(params_[Time].load(std::memory_order_relaxed));
    fb_smoother_.reset(params_[Feedback].load(std::memory_order_relaxed));
    mix_smoother_.reset(params_[Mix].load(std::memory_order_relaxed));
    reset();
}

void BuiltinDelay::reset() noexcept {
    std::ranges::fill(buf_l_, 0.0F);
    std::ranges::fill(buf_r_, 0.0F);
    write_pos_ = 0;
    lp_state_l_ = 0.0F;
    lp_state_r_ = 0.0F;
}

ParamInfo BuiltinDelay::param_info(std::uint32_t index) const noexcept {
    if (index < ParamCount) {
        return kDelayParams[index];
    }
    return {};
}

float BuiltinDelay::get_param_normalized(std::uint32_t param_id) const noexcept {
    if (param_id < ParamCount) {
        return params_[param_id].load(std::memory_order_acquire);
    }
    return 0.0F;
}

void BuiltinDelay::set_param_normalized(std::uint32_t param_id, float value) noexcept {
    if (param_id < ParamCount) {
        params_[param_id].store(std::clamp(value, 0.0F, 1.0F), std::memory_order_release);
    }
}

void BuiltinDelay::format_param(std::uint32_t param_id, float normalized, char* buf,
                                std::size_t buf_size) const noexcept {
    if (buf == nullptr || buf_size == 0) {
        return;
    }
    const float n = std::clamp(normalized, 0.0F, 1.0F);
    switch (param_id) {
    case Time:
        std::snprintf(buf, buf_size, "%.0f ms", static_cast<double>(map_delay_ms(n)));
        break;
    case Feedback:
        std::snprintf(buf, buf_size, "%.0f %%", static_cast<double>(map_feedback(n) * 100.0F));
        break;
    case HighCut:
        std::snprintf(buf, buf_size, "%.0f Hz", static_cast<double>(map_highcut_hz(n)));
        break;
    case Mix:
        std::snprintf(buf, buf_size, "%.0f %%", static_cast<double>(n * 100.0F));
        break;
    default:
        std::snprintf(buf, buf_size, "%.2f", static_cast<double>(n));
        break;
    }
}

void BuiltinDelay::process(const ProcessContext& ctx) noexcept {
    if (ctx.out_l == nullptr || ctx.out_r == nullptr || ctx.nframes == 0) {
        return;
    }

    const auto sr = static_cast<float>(ctx.sample_rate > 1000.0 ? ctx.sample_rate : sample_rate_);
    const float hc_hz = map_highcut_hz(params_[HighCut].load(std::memory_order_relaxed));
    const float lp_coeff =
        1.0F - std::exp(-2.0F * std::numbers::pi_v<float> * std::min(hc_hz, sr * 0.45F) / sr);

    time_smoother_.set_target(params_[Time].load(std::memory_order_relaxed));
    fb_smoother_.set_target(params_[Feedback].load(std::memory_order_relaxed));
    mix_smoother_.set_target(params_[Mix].load(std::memory_order_relaxed));

    const auto max_samples = static_cast<float>(kMaxDelaySamples - 4);

    for (std::uint32_t i = 0; i < ctx.nframes; ++i) {
        const float in_l = ctx.in_l != nullptr ? ctx.in_l[i] : ctx.out_l[i];
        const float in_r = ctx.in_r != nullptr ? ctx.in_r[i] : ctx.out_r[i];

        const float delay_ms = map_delay_ms(time_smoother_.next());
        const float fb = map_feedback(fb_smoother_.next());
        const float mix = std::clamp(mix_smoother_.next(), 0.0F, 1.0F);

        const float delay_samples_l = std::clamp(delay_ms * 0.001F * sr, 1.0F, max_samples);
        // Subtle 3% stereo spread on the right channel
        const float delay_samples_r = std::clamp(delay_samples_l * 1.03F, 1.0F, max_samples);

        const auto read_interp = [&](const std::vector<float>& buf, float delay_s) noexcept {
            const float read_f = static_cast<float>(write_pos_ + kMaxDelaySamples) - delay_s;
            const std::size_t idx0 = static_cast<std::size_t>(read_f) % kMaxDelaySamples;
            const std::size_t idx1 = (idx0 + 1) % kMaxDelaySamples;
            const float frac = read_f - std::floor(read_f);
            return buf[idx0] + frac * (buf[idx1] - buf[idx0]);
        };

        const float delayed_l = read_interp(buf_l_, delay_samples_l);
        const float delayed_r = read_interp(buf_r_, delay_samples_r);

        lp_state_l_ += lp_coeff * (delayed_l - lp_state_l_);
        lp_state_r_ += lp_coeff * (delayed_r - lp_state_r_);

        buf_l_[write_pos_] = in_l + lp_state_l_ * fb;
        buf_r_[write_pos_] = in_r + lp_state_r_ * fb;

        write_pos_ = (write_pos_ + 1) % kMaxDelaySamples;

        ctx.out_l[i] = in_l * (1.0F - mix) + delayed_l * mix;
        ctx.out_r[i] = in_r * (1.0F - mix) + delayed_r * mix;
    }
}

} // namespace baccan::audio
