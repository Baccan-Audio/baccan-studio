#include "audio/devices/builtin_reverb.hpp"

#include "audio/devices/basic_synth.hpp"
#include "audio/devices/builtin_delay.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace baccan::audio {

namespace {

constexpr std::array<std::size_t, 8> kBaseCombTunings{
    {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617}};
constexpr std::array<std::size_t, 4> kBaseAllpassTunings{{556, 441, 341, 225}};
constexpr std::size_t kStereoSpread = 23;

constexpr std::array<ParamInfo, BuiltinReverb::ParamCount> kReverbParams{{
    {BuiltinReverb::Size, "Room Size", "%", 0.75F},
    {BuiltinReverb::Damping, "Damping", "%", 0.40F},
    {BuiltinReverb::Width, "Stereo Width", "%", 1.00F},
    {BuiltinReverb::Mix, "Mix", "%", 0.30F}, // 100 % when inserted on Aux
}};

} // namespace

BuiltinReverb::BuiltinReverb(bool default_full_wet) noexcept {
    for (std::uint32_t i = 0; i < ParamCount; ++i) {
        params_[i].store(kReverbParams[i].default_normalized, std::memory_order_relaxed);
    }
    if (default_full_wet) {
        params_[Mix].store(1.0F, std::memory_order_relaxed);
    }
    activate(48000.0, 1024);
}

void BuiltinReverb::activate(double sample_rate, std::uint32_t /*max_frames*/) noexcept {
    sample_rate_ = sample_rate > 1000.0 ? sample_rate : 48000.0;
    const double scale = std::clamp(sample_rate_ / 44100.0, 0.5, 1.2);

    for (std::size_t i = 0; i < kNumCombs; ++i) {
        combs_l_[i].length = std::min<std::size_t>(
            kMaxCombLen - 1,
            static_cast<std::size_t>(static_cast<double>(kBaseCombTunings[i]) * scale));
        combs_r_[i].length = std::min<std::size_t>(
            kMaxCombLen - 1, static_cast<std::size_t>(
                                 static_cast<double>(kBaseCombTunings[i] + kStereoSpread) * scale));
    }
    for (std::size_t i = 0; i < kNumAllpasses; ++i) {
        allpass_l_[i].length = std::min<std::size_t>(
            kMaxAllpassLen - 1,
            static_cast<std::size_t>(static_cast<double>(kBaseAllpassTunings[i]) * scale));
        allpass_r_[i].length = std::min<std::size_t>(
            kMaxAllpassLen - 1,
            static_cast<std::size_t>(static_cast<double>(kBaseAllpassTunings[i] + kStereoSpread) *
                                     scale));
    }

    size_smoother_.set_sample_rate(sample_rate_, 10.0F);
    damp_smoother_.set_sample_rate(sample_rate_, 10.0F);
    width_smoother_.set_sample_rate(sample_rate_, 10.0F);
    mix_smoother_.set_sample_rate(sample_rate_, 10.0F);

    size_smoother_.reset(params_[Size].load(std::memory_order_relaxed));
    damp_smoother_.reset(params_[Damping].load(std::memory_order_relaxed));
    width_smoother_.reset(params_[Width].load(std::memory_order_relaxed));
    mix_smoother_.reset(params_[Mix].load(std::memory_order_relaxed));
    reset();
}

void BuiltinReverb::reset() noexcept {
    for (std::size_t i = 0; i < kNumCombs; ++i) {
        combs_l_[i].buffer.fill(0.0F);
        combs_l_[i].pos = 0;
        combs_l_[i].filter_store = 0.0F;
        combs_r_[i].buffer.fill(0.0F);
        combs_r_[i].pos = 0;
        combs_r_[i].filter_store = 0.0F;
    }
    for (std::size_t i = 0; i < kNumAllpasses; ++i) {
        allpass_l_[i].buffer.fill(0.0F);
        allpass_l_[i].pos = 0;
        allpass_r_[i].buffer.fill(0.0F);
        allpass_r_[i].pos = 0;
    }
}

ParamInfo BuiltinReverb::param_info(std::uint32_t index) const noexcept {
    if (index < ParamCount) {
        return kReverbParams[index];
    }
    return {};
}

float BuiltinReverb::get_param_normalized(std::uint32_t param_id) const noexcept {
    if (param_id < ParamCount) {
        return params_[param_id].load(std::memory_order_acquire);
    }
    return 0.0F;
}

void BuiltinReverb::set_param_normalized(std::uint32_t param_id, float value) noexcept {
    if (param_id < ParamCount) {
        params_[param_id].store(std::clamp(value, 0.0F, 1.0F), std::memory_order_release);
    }
}

void BuiltinReverb::format_param(std::uint32_t /*param_id*/, float normalized, char* buf,
                                 std::size_t buf_size) const noexcept {
    if (buf == nullptr || buf_size == 0) {
        return;
    }
    const float n = std::clamp(normalized, 0.0F, 1.0F);
    std::snprintf(buf, buf_size, "%.0f %%", static_cast<double>(n * 100.0F));
}

void BuiltinReverb::process(const ProcessContext& ctx) noexcept {
    if (ctx.out_l == nullptr || ctx.out_r == nullptr || ctx.nframes == 0) {
        return;
    }

    size_smoother_.set_target(params_[Size].load(std::memory_order_relaxed));
    damp_smoother_.set_target(params_[Damping].load(std::memory_order_relaxed));
    width_smoother_.set_target(params_[Width].load(std::memory_order_relaxed));
    mix_smoother_.set_target(params_[Mix].load(std::memory_order_relaxed));

    for (std::uint32_t i = 0; i < ctx.nframes; ++i) {
        const float in_l = ctx.in_l != nullptr ? ctx.in_l[i] : ctx.out_l[i];
        const float in_r = ctx.in_r != nullptr ? ctx.in_r[i] : ctx.out_r[i];
        const float mono_in = (in_l + in_r) * 0.035F;

        const float room = 0.70F + 0.28F * size_smoother_.next();
        const float damp1 = 0.4F * damp_smoother_.next();
        const float damp2 = 1.0F - damp1;
        const float width = width_smoother_.next();
        const float mix = mix_smoother_.next();

        float wet_l = 0.0F;
        float wet_r = 0.0F;
        for (std::size_t c = 0; c < kNumCombs; ++c) {
            wet_l += combs_l_[c].process(mono_in, room, damp1, damp2);
            wet_r += combs_r_[c].process(mono_in, room, damp1, damp2);
        }
        for (std::size_t a = 0; a < kNumAllpasses; ++a) {
            wet_l = allpass_l_[a].process(wet_l);
            wet_r = allpass_r_[a].process(wet_r);
        }

        const float wet1 = 0.5F * (1.0F + width);
        const float wet2 = 0.5F * (1.0F - width);
        const float rev_l = wet_l * wet1 + wet_r * wet2;
        const float rev_r = wet_r * wet1 + wet_l * wet2;

        ctx.out_l[i] = in_l * (1.0F - mix) + rev_l * mix;
        ctx.out_r[i] = in_r * (1.0F - mix) + rev_r * mix;
    }
}

std::unique_ptr<AudioDevice> create_builtin_device(std::string_view device_id, bool is_on_aux) {
    if (device_id == "builtin.basic_synth") {
        return std::make_unique<BasicSynth>();
    }
    if (device_id == "builtin.delay") {
        return std::make_unique<BuiltinDelay>(is_on_aux);
    }
    if (device_id == "builtin.reverb") {
        return std::make_unique<BuiltinReverb>(is_on_aux);
    }
    return nullptr;
}

} // namespace baccan::audio
