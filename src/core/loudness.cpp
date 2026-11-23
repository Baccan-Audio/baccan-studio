#include "core/loudness.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace baccan::core {

namespace {

constexpr double kNegInf = -std::numeric_limits<double>::infinity();
constexpr double kAbsoluteGate = -70.0; // LUFS

} // namespace

LoudnessMeter::LoudnessMeter(double sample_rate)
    : sample_rate_(sample_rate > 1000.0 ? sample_rate : 48000.0) {
    // 4x interpolator: 49-tap Blackman-windowed sinc centred on tap 24 (phase 0 = the input sample)
    for (std::size_t p = 0; p < 4; ++p) {
        for (std::size_t t = 0; t < 12; ++t) {
            const std::size_t i = p + 4U * t; // 0..47 (+ tap 48 only exists for phase 0: dropped)
            const double x = (static_cast<double>(i) - 24.0) / 4.0;
            const double sinc = x == 0.0 ? 1.0 : std::sin(std::numbers::pi * x) / (std::numbers::pi * x);
            const double w = 0.42 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / 48.0) +
                             0.08 * std::cos(4.0 * std::numbers::pi * static_cast<double>(i) / 48.0);
            fir_[p][t] = static_cast<float>(sinc * w);
        }
    }
    design_filters();
    reset();
}

void LoudnessMeter::design_filters() {
    // BS.1770-4 K-weighting, derived for the sample rate (same formulas as libebur128).
    const double fs = sample_rate_;
    {
        const double f0 = 1681.974450955533;
        const double q = 0.7071752369554196;
        const double gain_db = 3.999843853973347;
        const double k = std::tan(std::numbers::pi * f0 / fs);
        const double vh = std::pow(10.0, gain_db / 20.0);
        const double vb = std::pow(vh, 0.4996667741545416);
        const double a0 = 1.0 + k / q + k * k;
        for (Channel& c : ch_) {
            c.pre.b0 = (vh + vb * k / q + k * k) / a0;
            c.pre.b1 = 2.0 * (k * k - vh) / a0;
            c.pre.b2 = (vh - vb * k / q + k * k) / a0;
            c.pre.a1 = 2.0 * (k * k - 1.0) / a0;
            c.pre.a2 = (1.0 - k / q + k * k) / a0;
        }
    }
    {
        const double f0 = 38.13547087602444;
        const double q = 0.5003270373238773;
        const double k = std::tan(std::numbers::pi * f0 / fs);
        const double a0 = 1.0 + k / q + k * k;
        for (Channel& c : ch_) {
            c.rlb.b0 = 1.0;
            c.rlb.b1 = -2.0;
            c.rlb.b2 = 1.0;
            c.rlb.a1 = 2.0 * (k * k - 1.0) / a0;
            c.rlb.a2 = (1.0 - k / q + k * k) / a0;
        }
    }
}

void LoudnessMeter::reset() {
    for (Channel& c : ch_) {
        c.pre.z1 = c.pre.z2 = c.rlb.z1 = c.rlb.z2 = 0.0;
        c.history.fill(0.0F);
        c.hist_pos = 0;
    }
    step_frames_ = std::max<std::size_t>(1, static_cast<std::size_t>(std::llround(sample_rate_ * 0.1)));
    step_fill_ = 0;
    step_energy_ = 0.0;
    steps_.clear();
    total_steps_ = 0;
    gating_blocks_.clear();
    short_term_.clear();
    sample_peak_ = 0.0;
    true_peak_ = 0.0;
}

void LoudnessMeter::set_sample_rate(double sample_rate) {
    sample_rate_ = sample_rate > 1000.0 ? sample_rate : 48000.0;
    design_filters();
    reset();
}

void LoudnessMeter::push_true_peak(Channel& ch, float sample) {
    ch.history[ch.hist_pos] = sample;
    // Output phase p interpolates between the newest samples: y_p = sum_t x[n - t] * h[p + 4t]
    double best = 0.0;
    for (std::size_t p = 0; p < 4; ++p) {
        double acc = 0.0;
        for (std::size_t t = 0; t < 12; ++t) {
            const std::size_t idx = (ch.hist_pos + ch.history.size() - t) % ch.history.size();
            acc += static_cast<double>(ch.history[idx]) * static_cast<double>(fir_[p][t]);
        }
        best = std::max(best, std::fabs(acc));
    }
    true_peak_ = std::max(true_peak_, best);
    ch.hist_pos = (ch.hist_pos + 1U) % ch.history.size();
}

void LoudnessMeter::process(const float* left, const float* right, std::size_t frames) {
    if (left == nullptr || right == nullptr) {
        return;
    }
    for (std::size_t i = 0; i < frames; ++i) {
        const std::array<float, 2> in{left[i], right[i]};
        double energy = 0.0;
        for (std::size_t c = 0; c < 2; ++c) {
            sample_peak_ = std::max(sample_peak_, static_cast<double>(std::fabs(in[c])));
            push_true_peak(ch_[c], in[c]);
            const double y = ch_[c].rlb.process(ch_[c].pre.process(static_cast<double>(in[c])));
            energy += y * y;
        }
        step_energy_ += energy;
        if (++step_fill_ == step_frames_) {
            end_of_step();
        }
    }
}

void LoudnessMeter::end_of_step() {
    steps_.push_back(step_energy_ / static_cast<double>(step_frames_));
    step_energy_ = 0.0;
    step_fill_ = 0;
    ++total_steps_;
    if (steps_.size() > 30) {
        steps_.erase(steps_.begin());
    }
    // 400 ms block every 100 ms (75 % overlap)
    if (steps_.size() >= 4) {
        double sum = 0.0;
        for (std::size_t i = steps_.size() - 4; i < steps_.size(); ++i) {
            sum += steps_[i];
        }
        gating_blocks_.push_back(sum / 4.0);
        if (gating_blocks_.size() > 3'000'000) {
            gating_blocks_.erase(gating_blocks_.begin(), gating_blocks_.begin() + 1'000'000);
        }
    }
    // 3 s short-term value once per second
    if (steps_.size() >= 30 && total_steps_ % 10 == 0) {
        double sum = 0.0;
        for (const double s : steps_) {
            sum += s;
        }
        short_term_.push_back(sum / 30.0);
    }
}

double LoudnessMeter::loudness_of(double mean_square_sum) noexcept {
    return mean_square_sum <= 0.0 ? kNegInf : -0.691 + 10.0 * std::log10(mean_square_sum);
}

double LoudnessMeter::momentary() const noexcept {
    if (steps_.size() < 4) {
        return kNegInf;
    }
    double sum = 0.0;
    for (std::size_t i = steps_.size() - 4; i < steps_.size(); ++i) {
        sum += steps_[i];
    }
    return loudness_of(sum / 4.0);
}

double LoudnessMeter::short_term() const noexcept {
    if (steps_.size() < 30) {
        return kNegInf;
    }
    double sum = 0.0;
    for (const double s : steps_) {
        sum += s;
    }
    return loudness_of(sum / 30.0);
}

double LoudnessMeter::integrated() const {
    double abs_sum = 0.0;
    std::size_t abs_count = 0;
    for (const double z : gating_blocks_) {
        if (loudness_of(z) > kAbsoluteGate) {
            abs_sum += z;
            ++abs_count;
        }
    }
    if (abs_count == 0) {
        return kNegInf;
    }
    const double relative_gate = loudness_of(abs_sum / static_cast<double>(abs_count)) - 10.0;
    double sum = 0.0;
    std::size_t count = 0;
    for (const double z : gating_blocks_) {
        const double l = loudness_of(z);
        if (l > kAbsoluteGate && l > relative_gate) {
            sum += z;
            ++count;
        }
    }
    return count == 0 ? kNegInf : loudness_of(sum / static_cast<double>(count));
}

double LoudnessMeter::loudness_range() const {
    std::vector<double> values;
    double abs_sum = 0.0;
    for (const double z : short_term_) {
        if (loudness_of(z) > kAbsoluteGate) {
            values.push_back(z);
            abs_sum += z;
        }
    }
    if (values.size() < 2) {
        return 0.0;
    }
    const double relative_gate = loudness_of(abs_sum / static_cast<double>(values.size())) - 20.0;
    std::vector<double> gated;
    for (const double z : values) {
        if (loudness_of(z) > relative_gate) {
            gated.push_back(loudness_of(z));
        }
    }
    if (gated.size() < 2) {
        return 0.0;
    }
    std::ranges::sort(gated);
    const auto at = [&](double p) {
        return gated[static_cast<std::size_t>(std::lround(p * static_cast<double>(gated.size() - 1)))];
    };
    return at(0.95) - at(0.10);
}

double LoudnessMeter::to_db(double linear) noexcept {
    return linear <= 0.0 ? kNegInf : 20.0 * std::log10(linear);
}

} // namespace baccan::core
