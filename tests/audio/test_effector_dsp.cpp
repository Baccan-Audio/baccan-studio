// Baccan Effector (baccan.effector): every one of the ten effects stays finite and bounded, is
// silent on silence, does what its name says on a known signal (the shifter moves a tone by the
// right number of hertz, the crusher quantizes to the right number of levels, the tremolo and the
// auto-pan move the gain the right way), Mix 0 is the dry signal, and a change of effect while
// playing does not click.
#include "audio/devices/device.hpp"
#include "baccan_fx/effector.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <numbers>
#include <set>
#include <string>
#include <vector>

using baccan::fx::BaccanEffector;
using baccan::fx::EffectorMode;
using Catch::Approx;
using E = BaccanEffector;

namespace {

constexpr double kRate = 48000.0;
constexpr std::uint32_t kBlock = 256;

std::vector<float> sine(double hz, std::size_t n, float amp = 0.5F) {
    std::vector<float> v(n);
    for (std::size_t i = 0; i < n; ++i) {
        v[i] = amp * static_cast<float>(std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / kRate));
    }
    return v;
}

struct Out {
    std::vector<float> l;
    std::vector<float> r;
};

Out run(E& fx, const std::vector<float>& in_l, const std::vector<float>& in_r) {
    Out o{std::vector<float>(in_l.size()), std::vector<float>(in_r.size())};
    for (std::size_t at = 0; at < in_l.size(); at += kBlock) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(kBlock, in_l.size() - at));
        baccan::audio::ProcessContext ctx{};
        ctx.in_l = in_l.data() + at;
        ctx.in_r = in_r.data() + at;
        ctx.out_l = o.l.data() + at;
        ctx.out_r = o.r.data() + at;
        ctx.nframes = n;
        ctx.sample_rate = kRate;
        fx.process(ctx);
    }
    return o;
}

std::unique_ptr<E> effector(EffectorMode mode, float mix = 1.0F) {
    auto fx = std::make_unique<E>();
    fx->set_param_normalized(E::Effect, E::mode_normalized(mode));
    fx->set_param_normalized(E::Mix, mix);
    fx->activate(kRate, kBlock);
    return fx;
}

/// Magnitude of one frequency (Goertzel) over a span.
double level_at(const std::vector<float>& x, std::size_t from, std::size_t to, double hz) {
    const double w = 2.0 * std::numbers::pi * hz / kRate;
    const double c = 2.0 * std::cos(w);
    double s1 = 0.0;
    double s2 = 0.0;
    for (std::size_t i = from; i < to; ++i) {
        const double s0 = x[i] + c * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    return std::sqrt(s1 * s1 + s2 * s2 - c * s1 * s2) / static_cast<double>(to - from);
}

float peak(const std::vector<float>& x, std::size_t from = 0) {
    float p = 0.0F;
    for (std::size_t i = from; i < x.size(); ++i) {
        p = std::max(p, std::fabs(x[i]));
    }
    return p;
}

} // namespace

TEST_CASE("Effector: every effect and preset is finite, bounded and silent on silence", "[audio][fx][effector]") {
    const auto tone = sine(220.0, 48000);
    const std::vector<float> silence(24000, 0.0F);
    for (std::uint32_t m = 0; m < E::kModeCount; ++m) {
        const auto mode = static_cast<EffectorMode>(m);
        INFO(E::mode_name(mode));
        for (const float fb : {0.0F, 0.5F, 1.0F}) {
            for (const float depth : {0.0F, 1.0F}) {
                auto fx = effector(mode);
                fx->set_param_normalized(E::Feedback, fb);
                fx->set_param_normalized(E::Depth, depth);
                fx->set_param_normalized(E::Rate, 0.8F);
                fx->set_param_normalized(E::Stereo, 1.0F);
                const auto out = run(*fx, tone, tone);
                CHECK(std::all_of(out.l.begin(), out.l.end(), [](float v) { return std::isfinite(v); }));
                CHECK(peak(out.l) < 4.0F);
                CHECK(peak(out.r) < 4.0F);
                fx->reset();
                const auto quiet = run(*fx, silence, silence);
                CHECK(peak(quiet.l) < 1.0e-6F);
                CHECK(peak(quiet.r) < 1.0e-6F);
            }
        }
    }
    E fx;
    std::set<std::string> names;
    std::set<EffectorMode> modes;
    for (std::uint32_t p = 0; p < fx.preset_count(); ++p) {
        REQUIRE(fx.load_preset(p));
        names.insert(fx.preset_name(p));
        modes.insert(E::mode_for(fx.get_param_normalized(E::Effect)));
        fx.activate(kRate, kBlock);
        const auto out = run(fx, tone, tone);
        INFO(fx.preset_name(p));
        CHECK(peak(out.l) > 0.01F);
        CHECK(peak(out.l) < 4.0F);
    }
    CHECK(names.size() == fx.preset_count());
    CHECK(modes.size() == E::kModeCount); // every effect has at least one preset
}

TEST_CASE("Effector: Mix 0 is the dry signal times Output", "[audio][fx][effector]") {
    const auto tone = sine(330.0, 9600);
    for (std::uint32_t m = 0; m < E::kModeCount; ++m) {
        auto fx = effector(static_cast<EffectorMode>(m), 0.0F);
        const auto out = run(*fx, tone, tone);
        for (std::size_t i = 0; i < tone.size(); ++i) {
            REQUIRE(out.l[i] == Approx(tone[i]).margin(1e-6));
        }
    }
}

TEST_CASE("Effector: frequency shifter moves a tone by the shift", "[audio][fx][effector]") {
    auto fx = effector(EffectorMode::FreqShifter);
    fx->set_param_normalized(E::Depth, 0.0F);
    fx->set_param_normalized(E::Feedback, 0.0F);
    fx->set_param_normalized(E::Stereo, 0.0F);
    // +250 Hz: b |b| = 0.25 -> b = 0.5 -> Color 0.75
    fx->set_param_normalized(E::Color, 0.75F);
    REQUIRE(E::shift_hz(0.75F) == Approx(250.0F));
    const auto tone = sine(1000.0, 48000);
    const auto out = run(*fx, tone, tone);
    const double up = level_at(out.l, 4800, 48000, 1250.0);
    const double down = level_at(out.l, 4800, 48000, 750.0);
    const double orig = level_at(out.l, 4800, 48000, 1000.0);
    CHECK(up > 0.2);
    CHECK(up > 20.0 * down); // the image is rejected by more than 26 dB
    CHECK(up > 20.0 * orig);
}

TEST_CASE("Effector: bitcrusher quantizes to the bit depth and holds samples", "[audio][fx][effector]") {
    auto fx = effector(EffectorMode::Bitcrusher);
    fx->set_param_normalized(E::Depth, 0.5F);    // 9 bits -> 256 steps per unit
    fx->set_param_normalized(E::Color, 1.0F / 7.0F); // half the sample rate
    fx->set_param_normalized(E::Feedback, 0.0F);
    fx->set_param_normalized(E::Stereo, 0.0F);
    const auto tone = sine(440.0, 4800, 0.7F);
    const auto out = run(*fx, tone, tone);
    std::set<float> levels;
    std::size_t repeats = 0;
    for (std::size_t i = 1000; i < out.l.size(); ++i) {
        const float steps = out.l[i] * 256.0F;
        CHECK(steps == Approx(std::round(steps)).margin(1e-3));
        repeats += out.l[i] == out.l[i - 1] ? 1U : 0U;
    }
    CHECK(repeats > (out.l.size() - 1000) / 3); // every value held for two samples
}

TEST_CASE("Effector: tremolo moves the level, auto-pan moves it opposite on each side", "[audio][fx][effector]") {
    auto fx = effector(EffectorMode::Tremolo);
    fx->set_param_normalized(E::Depth, 1.0F);
    fx->set_param_normalized(E::Color, 0.0F);
    fx->set_param_normalized(E::Rate, std::log(2.0F / 0.02F) / std::log(1000.0F)); // 2 Hz
    fx->set_param_normalized(E::Stereo, 1.0F);
    REQUIRE(E::rate_hz_for(fx->get_param_normalized(E::Rate)) == Approx(2.0F).epsilon(1e-3));
    const std::vector<float> dc(48000, 0.5F);
    const auto out = run(*fx, dc, dc);
    // a quarter period in (125 ms): left at its peak, right at its trough
    CHECK(out.l[6000] == Approx(0.5F).margin(0.01F));
    CHECK(out.r[6000] == Approx(0.0F).margin(0.01F));
    CHECK(out.l[18000] == Approx(0.0F).margin(0.01F));
    CHECK(out.r[18000] == Approx(0.5F).margin(0.01F));
}

TEST_CASE("Effector: ring modulator moves a tone to the sum and difference", "[audio][fx][effector]") {
    auto fx = effector(EffectorMode::RingMod);
    fx->set_param_normalized(E::Depth, 0.0F);
    fx->set_param_normalized(E::Feedback, 0.0F);
    fx->set_param_normalized(E::Color, 0.5F); // 320 Hz
    const auto tone = sine(1000.0, 48000);
    const auto out = run(*fx, tone, tone);
    CHECK(level_at(out.l, 4800, 48000, 1320.0) > 0.1);
    CHECK(level_at(out.l, 4800, 48000, 680.0) > 0.1);
    CHECK(level_at(out.l, 4800, 48000, 1000.0) < 0.01);
}

TEST_CASE("Effector: switching the effect while playing does not click", "[audio][fx][effector]") {
    auto fx = effector(EffectorMode::Phaser);
    const auto tone = sine(200.0, 2400, 0.3F);
    std::vector<float> all;
    for (std::uint32_t m = 0; m < E::kModeCount * 2; ++m) {
        fx->set_param_normalized(E::Effect, E::mode_normalized(static_cast<EffectorMode>(m % E::kModeCount)));
        const auto out = run(*fx, tone, tone);
        all.insert(all.end(), out.l.begin(), out.l.end());
    }
    float jump = 0.0F;
    for (std::size_t i = 1; i < all.size(); ++i) {
        jump = std::max(jump, std::fabs(all[i] - all[i - 1]));
    }
    CHECK(jump < 0.5F);
}

TEST_CASE("Effector: stutter repeats the slice it has just played", "[audio][fx][effector]") {
    auto fx = effector(EffectorMode::Stutter);
    fx->set_param_normalized(E::Depth, 1.0F);  // always repeat
    fx->set_param_normalized(E::Feedback, 0.0F);
    fx->set_param_normalized(E::Color, 0.0F);  // 20 ms = 960 samples
    std::vector<float> ramp(9600);
    for (std::size_t i = 0; i < ramp.size(); ++i) {
        ramp[i] = static_cast<float>(i) / 9600.0F;
    }
    const auto out = run(*fx, ramp, ramp);
    // from the first boundary on, the output loops the first slice: it never reaches the late input
    CHECK(peak(out.l, 2000) < 0.11F);
}

TEST_CASE("Effector: parameters show what they mean in the chosen effect", "[audio][fx][effector]") {
    E fx;
    char buf[64] = {};
    fx.format_param(E::Effect, E::mode_normalized(EffectorMode::Vowel), buf, sizeof buf);
    CHECK(std::string(buf) == "Vowel");
    fx.set_param_normalized(E::Effect, E::mode_normalized(EffectorMode::Bitcrusher));
    fx.format_param(E::Depth, 0.5F, buf, sizeof buf);
    CHECK(std::string(buf) == "9.0 bit");
    fx.set_param_normalized(E::Effect, E::mode_normalized(EffectorMode::FreqShifter));
    fx.format_param(E::Color, 0.75F, buf, sizeof buf);
    CHECK(std::string(buf) == "+250.0 Hz");
}
