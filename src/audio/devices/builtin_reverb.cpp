#include "audio/devices/builtin_reverb.hpp"

#include "audio/devices/basic_synth.hpp"
#include "audio/devices/builtin_delay.hpp"
#if __has_include("baccan_drums/drum_machine_dsp.hpp")
#include "baccan_drums/drum_machine_dsp.hpp"
#define BACCAN_HAS_DRUMS_DSP 1
#endif
#if __has_include("baccan_sampler/sampler_device.hpp")
#include "baccan_sampler/sampler_device.hpp"
#include "baccan_sampler/player_device.hpp"
#define BACCAN_HAS_SAMPLER_DSP 1
#endif
#include "baccan_fx/analyzers.hpp"
#include "baccan_fx/fx_suite_dsp.hpp"
#include "baccan_fx/limiter.hpp"
#include "baccan_fx/livetune.hpp"
#include "baccan_fx/vocoder.hpp"
#include "baccan_fx/voice.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>

namespace baccan::audio {

namespace {

constexpr std::array<std::size_t, 8> kBaseCombTunings{
    {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617}};
constexpr std::array<std::size_t, 4> kBaseAllpassTunings{{556, 441, 341, 225}};
constexpr std::size_t kStereoSpread = 23;

constexpr std::array<ParamInfo, BuiltinReverb::ParamCount> kReverbParams{{
    {BuiltinReverb::Size,     "Room Size",    "%",  0.75F, "TANK"},
    {BuiltinReverb::Damping,  "Damping",      "%",  0.40F, "TANK"},
    {BuiltinReverb::Width,    "Stereo Width", "%",  1.00F, "OUTPUT"},
    {BuiltinReverb::Mix,      "Mix",          "%",  0.30F, "OUTPUT"},
    {BuiltinReverb::PreDelay, "Pre-Delay",    "ms", 0.12F, "INPUT"},
    {BuiltinReverb::LowCut,   "Low-Cut",      "Hz", 0.15F, "INPUT"},
    {BuiltinReverb::HighCut,  "High-Cut",     "Hz", 0.75F, "INPUT"},
}};

struct ReverbPreset {
    const char*                                 name;
    std::array<float, BuiltinReverb::ParamCount> values;
};

constexpr std::array<ReverbPreset, 5> kReverbPresets{{
    {"Concert Hall",         {0.82F, 0.38F, 1.0F,  0.35F, 0.18F, 0.20F, 0.72F}},
    {"Tight Studio Room",    {0.42F, 0.55F, 0.85F, 0.25F, 0.05F, 0.25F, 0.65F}},
    {"Lush Vocal Plate",     {0.76F, 0.25F, 1.0F,  0.32F, 0.24F, 0.30F, 0.85F}},
    {"Ambient Cathedral",    {0.95F, 0.20F, 1.0F,  0.48F, 0.35F, 0.18F, 0.80F}},
    {"Dark Vintage Chamber", {0.68F, 0.72F, 0.75F, 0.30F, 0.12F, 0.35F, 0.40F}},
}};

float map_predelay_ms(float norm) noexcept {
    return 150.0F * std::clamp(norm, 0.0F, 1.0F);
}

float map_lowcut_hz(float norm) noexcept {
    const float n = std::clamp(norm, 0.0F, 1.0F);
    return 20.0F + 580.0F * (n * n);
}

float map_highcut_hz(float norm) noexcept {
    const float n = std::clamp(norm, 0.0F, 1.0F);
    return 1000.0F * std::pow(18.0F, n);
}

} // namespace

BuiltinReverb::BuiltinReverb(bool default_full_wet,
                             const char* device_id,
                             const char* device_name) noexcept
    : device_id_(device_id)
    , device_name_(device_name) {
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
    predelay_buf_.fill(0.0F);
    predelay_write_ = 0;
    hp_state_       = 0.0F;
    lp_state_       = 0.0F;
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

void BuiltinReverb::format_param(std::uint32_t param_id, float normalized, char* buf,
                                 std::size_t buf_size) const noexcept {
    if (buf == nullptr || buf_size == 0) {
        return;
    }
    const float n = std::clamp(normalized, 0.0F, 1.0F);
    switch (param_id) {
    case PreDelay:
        std::snprintf(buf, buf_size, "%.0f ms", static_cast<double>(map_predelay_ms(n)));
        break;
    case LowCut:
        std::snprintf(buf, buf_size, "%.0f Hz", static_cast<double>(map_lowcut_hz(n)));
        break;
    case HighCut:
        std::snprintf(buf, buf_size, "%.0f Hz", static_cast<double>(map_highcut_hz(n)));
        break;
    default:
        std::snprintf(buf, buf_size, "%.0f %%", static_cast<double>(n * 100.0F));
        break;
    }
}

std::uint32_t BuiltinReverb::preset_count() const noexcept {
    return static_cast<std::uint32_t>(kReverbPresets.size());
}

const char* BuiltinReverb::preset_name(std::uint32_t index) const noexcept {
    return index < kReverbPresets.size() ? kReverbPresets[index].name : "";
}

bool BuiltinReverb::load_preset(std::uint32_t index) noexcept {
    if (index >= kReverbPresets.size()) {
        return false;
    }
    for (std::uint32_t i = 0; i < ParamCount; ++i) {
        set_param_normalized(i, kReverbPresets[index].values[i]);
    }
    return true;
}

void BuiltinReverb::process(const ProcessContext& ctx) noexcept {
    if (ctx.out_l == nullptr || ctx.out_r == nullptr || ctx.nframes == 0) {
        return;
    }

    const auto sr = static_cast<float>(ctx.sample_rate > 1000.0 ? ctx.sample_rate : sample_rate_);
    const float predelay_ms = map_predelay_ms(params_[PreDelay].load(std::memory_order_relaxed));
    const auto predelay_samples = std::clamp<std::size_t>(
        static_cast<std::size_t>(predelay_ms * 0.001F * sr), 0, kMaxPreDelayLen - 2);
    const float lc_hz = map_lowcut_hz(params_[LowCut].load(std::memory_order_relaxed));
    const float hc_hz = map_highcut_hz(params_[HighCut].load(std::memory_order_relaxed));
    constexpr float kTwoPi = 2.0F * std::numbers::pi_v<float>;
    const float hp_c = 1.0F - std::exp(-kTwoPi * lc_hz / sr);
    const float lp_c = 1.0F - std::exp(-kTwoPi * std::min(hc_hz, sr * 0.45F) / sr);

    size_smoother_.set_target(params_[Size].load(std::memory_order_relaxed));
    damp_smoother_.set_target(params_[Damping].load(std::memory_order_relaxed));
    width_smoother_.set_target(params_[Width].load(std::memory_order_relaxed));
    mix_smoother_.set_target(params_[Mix].load(std::memory_order_relaxed));

    for (std::uint32_t i = 0; i < ctx.nframes; ++i) {
        const float in_l = ctx.in_l != nullptr ? ctx.in_l[i] : ctx.out_l[i];
        const float in_r = ctx.in_r != nullptr ? ctx.in_r[i] : ctx.out_r[i];
        const float raw_mono = (in_l + in_r) * 0.035F;

        predelay_buf_[predelay_write_] = raw_mono;
        const std::size_t read_idx =
            (predelay_write_ + kMaxPreDelayLen - predelay_samples) % kMaxPreDelayLen;
        predelay_write_ = (predelay_write_ + 1) % kMaxPreDelayLen;
        const float delayed_mono = predelay_buf_[read_idx];

        hp_state_ += hp_c * (delayed_mono - hp_state_);
        const float hp_out = delayed_mono - hp_state_;
        lp_state_ += lp_c * (hp_out - lp_state_);
        const float mono_in = lp_state_;

        const float room  = 0.70F + 0.28F * size_smoother_.next();
        const float damp1 = 0.4F * damp_smoother_.next();
        const float damp2 = 1.0F - damp1;
        const float width = width_smoother_.next();
        const float mix   = mix_smoother_.next();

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

        const float wet1  = 0.5F * (1.0F + width);
        const float wet2  = 0.5F * (1.0F - width);
        const float rev_l = wet_l * wet1 + wet_r * wet2;
        const float rev_r = wet_r * wet1 + wet_l * wet2;

        ctx.out_l[i] = in_l * (1.0F - mix) + rev_l * mix;
        ctx.out_r[i] = in_r * (1.0F - mix) + rev_r * mix;
    }
}

std::unique_ptr<AudioDevice> create_builtin_device(std::string_view device_id, bool is_on_aux) {
    if (device_id == "builtin.basic_synth") {
        return std::make_unique<BasicSynth>("builtin.basic_synth", "Baccan Multi-Wave Synth");
    }
    if (device_id == "baccan.synth") {
        return std::make_unique<BasicSynth>("baccan.synth", "Baccan Multi-Wave Synth");
    }
    if (device_id == "builtin.delay") {
        return std::make_unique<BuiltinDelay>(is_on_aux, "builtin.delay", "Baccan Delay Pro");
    }
    if (device_id == "baccan.delay") {
        return std::make_unique<BuiltinDelay>(is_on_aux, "baccan.delay", "Baccan Delay Pro");
    }
    if (device_id == "builtin.reverb") {
        return std::make_unique<BuiltinReverb>(is_on_aux, "builtin.reverb", "Baccan Reverb Pro");
    }
    if (device_id == "baccan.reverb") {
        return std::make_unique<BuiltinReverb>(is_on_aux, "baccan.reverb", "Baccan Reverb Pro");
    }
    if (device_id == "baccan.chorus") {
        return std::make_unique<fx::BaccanChorus>(is_on_aux);
    }
    if (device_id == "baccan.livetune") {
        return std::make_unique<fx::BaccanLiveTune>();
    }
    if (device_id == "baccan.vocoder") {
        return std::make_unique<fx::BaccanVocoder>();
    }
    if (device_id == "baccan.eq3") {
        return std::make_unique<fx::BaccanEq3>();
    }
    if (device_id == "baccan.compressor") {
        return std::make_unique<fx::BaccanCompressor>(is_on_aux);
    }
    if (device_id == "baccan.limiter") {
        return std::make_unique<fx::BaccanLimiter>(is_on_aux);
    }
    if (device_id == "baccan.voice") {
        return std::make_unique<fx::BaccanVoice>();
    }
    if (device_id == "baccan.spectrum") {
        return std::make_unique<fx::BaccanSpectrum>();
    }
    if (device_id == "baccan.scope") {
        return std::make_unique<fx::BaccanScope>();
    }
    if (device_id == "baccan.vectorscope") {
        return std::make_unique<fx::BaccanVectorscope>();
    }
    if (device_id == "baccan.meter") {
        return std::make_unique<fx::BaccanMeter>();
    }
    if (device_id == "baccan.visualizer") {
        return std::make_unique<fx::BaccanVisualizer>();
    }
#ifdef BACCAN_HAS_SAMPLER_DSP
    if (device_id == "baccan.sampler") {
        return std::make_unique<sampler::BaccanSampler>();
    }
    if (device_id == "baccan.player") {
        return std::make_unique<sampler::BaccanPlayer>();
    }
#endif
#ifdef BACCAN_HAS_DRUMS_DSP
    if (device_id == "baccan.drums") {
        return std::make_unique<drums::BaccanDrums>();
    }
#endif
    return nullptr;
}

} // namespace baccan::audio
