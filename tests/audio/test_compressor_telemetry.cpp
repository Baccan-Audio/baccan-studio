// The Baccan Bus Compressor reports what it does (levels, the compressor's and the soft limiter's
// reductions, the sidechain) without changing a single output sample: its audio is compared bit for
// bit with the processor as it was before the telemetry was added, so old projects sound the same.
#include "baccan_fx/fx_suite_dsp.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <numbers>
#include <vector>

using namespace baccan;
using Catch::Approx;
using Comp = fx::BaccanCompressor;

namespace {

/// `BaccanCompressor::process` exactly as released before the editor (baccan-fx 043c6f1): the
/// reference the current processor must match sample for sample.
class LegacyCompressor {
public:
    std::array<float, 7> params{};
    double sample_rate_ = 48000.0;
    float env_db_ = -96.0F;

    void process(const audio::ProcessContext& ctx) noexcept {
        if (ctx.out_l == nullptr || ctx.out_r == nullptr || ctx.nframes == 0) {
            return;
        }
        const auto sr = static_cast<float>(ctx.sample_rate > 1000.0 ? ctx.sample_rate : sample_rate_);
        const bool keyed = ctx.sidechain_l != nullptr && ctx.sidechain_r != nullptr;
        const float thresh_db  = -48.0F + 48.0F * params[0];
        const float ratio_n    = params[1];
        const float ratio      = 1.0F + 19.0F * (ratio_n * ratio_n);
        const float att_n      = params[2];
        const float attack_ms  = 0.5F + 99.5F * (att_n * att_n);
        const float rel_n      = params[3];
        const float release_ms = 10.0F + 990.0F * (rel_n * rel_n);
        const float makeup_db  = 24.0F * params[4];
        const bool limiter_on  = params[5] >= 0.5F;
        const float mix        = params[6];

        const float att_coeff = std::exp(-1.0F / (sr * attack_ms * 0.001F));
        const float rel_coeff = std::exp(-1.0F / (sr * release_ms * 0.001F));
        const float slope     = 1.0F - (1.0F / ratio);

        for (std::uint32_t i = 0; i < ctx.nframes; ++i) {
            const float in_l = ctx.in_l != nullptr ? ctx.in_l[i] : ctx.out_l[i];
            const float in_r = ctx.in_r != nullptr ? ctx.in_r[i] : ctx.out_r[i];

            const float peak = keyed ? std::max({std::abs(ctx.sidechain_l[i]),
                                                 std::abs(ctx.sidechain_r[i]), 1e-5F})
                                     : std::max({std::abs(in_l), std::abs(in_r), 1e-5F});
            const float det_db = 20.0F * std::log10(peak);

            if (det_db > env_db_) {
                env_db_ = att_coeff * env_db_ + (1.0F - att_coeff) * det_db;
            } else {
                env_db_ = rel_coeff * env_db_ + (1.0F - rel_coeff) * det_db;
            }

            float gr_db = 0.0F;
            if (env_db_ > thresh_db) {
                gr_db = -(env_db_ - thresh_db) * slope;
            }
            const float gain = std::pow(10.0F, (gr_db + makeup_db) * 0.05F);

            float comp_l = in_l * gain;
            float comp_r = in_r * gain;
            if (limiter_on) {
                comp_l = std::tanh(comp_l);
                comp_r = std::tanh(comp_r);
            }

            ctx.out_l[i] = in_l * (1.0F - mix) + comp_l * mix;
            ctx.out_r[i] = in_r * (1.0F - mix) + comp_r * mix;
        }
    }
};

struct Signal {
    std::vector<float> l;
    std::vector<float> r;
};

/// Bursts of a chord with noise, getting louder (to +6 dBFS) and quieter: every part of the curve.
Signal program(std::size_t frames, double rate, std::uint32_t seed) {
    Signal s{std::vector<float>(frames), std::vector<float>(frames)};
    for (std::size_t i = 0; i < frames; ++i) {
        seed = seed * 1664525U + 1013904223U;
        const double t = static_cast<double>(i) / rate;
        const double env = 0.05 + 1.95 * (0.5 + 0.5 * std::sin(2.0 * std::numbers::pi * 0.7 * t));
        const double burst = (static_cast<std::size_t>(t * 8.0) % 3 == 0) ? 1.0 : 0.25;
        const double noise = (static_cast<double>(seed >> 8U) / 8388608.0 - 1.0) * 0.2;
        const double tone = std::sin(2.0 * std::numbers::pi * 110.0 * t) + 0.5 * std::sin(2.0 * std::numbers::pi * 277.0 * t);
        s.l[i] = static_cast<float>(env * burst * (0.6 * tone + noise));
        s.r[i] = static_cast<float>(env * burst * (0.6 * std::sin(2.0 * std::numbers::pi * 165.0 * t) - noise));
    }
    return s;
}

struct Case {
    std::array<float, 7> params;
    bool keyed;
    bool in_place;
    bool null_input; ///< in_l / in_r null: the device reads out_l / out_r
};

/// Runs both processors over the same audio in uneven blocks, changing the parameters halfway.
void compare(const Case& c, double rate, const std::array<float, 7>& later) {
    constexpr std::size_t kFrames = 48000;
    const Signal in = program(kFrames, rate, 7U);
    const Signal key = program(kFrames, rate, 99U);
    auto dev = std::make_unique<Comp>();
    dev->activate(rate, 4096);
    LegacyCompressor ref;
    ref.sample_rate_ = rate;
    for (std::uint32_t p = 0; p < 7; ++p) {
        dev->set_param_normalized(p, c.params[p]);
        ref.params[p] = std::clamp(c.params[p], 0.0F, 1.0F);
    }
    std::vector<float> a_l = in.l;
    std::vector<float> a_r = in.r;
    std::vector<float> b_l = in.l;
    std::vector<float> b_r = in.r;
    std::vector<float> out_l(kFrames);
    std::vector<float> out_r(kFrames);
    std::vector<float> ref_l(kFrames);
    std::vector<float> ref_r(kFrames);
    constexpr std::array<std::uint32_t, 6> kBlocks{{1, 37, 256, 511, 1024, 64}};
    std::size_t pos = 0;
    std::size_t k = 0;
    bool changed = false;
    while (pos < kFrames) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(kBlocks[k++ % kBlocks.size()], kFrames - pos));
        if (!changed && pos >= kFrames / 2) {
            changed = true;
            for (std::uint32_t p = 0; p < 7; ++p) {
                dev->set_param_normalized(p, later[p]);
                ref.params[p] = later[p];
            }
        }
        const auto run = [&](auto& proc, std::vector<float>& work_l, std::vector<float>& work_r, std::vector<float>& o_l,
                             std::vector<float>& o_r) {
            audio::ProcessContext ctx{};
            ctx.nframes = n;
            ctx.sample_rate = rate;
            if (c.in_place || c.null_input) {
                ctx.out_l = work_l.data() + pos;
                ctx.out_r = work_r.data() + pos;
                ctx.in_l = c.null_input ? nullptr : ctx.out_l;
                ctx.in_r = c.null_input ? nullptr : ctx.out_r;
            } else {
                ctx.in_l = work_l.data() + pos;
                ctx.in_r = work_r.data() + pos;
                ctx.out_l = o_l.data() + pos;
                ctx.out_r = o_r.data() + pos;
            }
            if (c.keyed) {
                ctx.sidechain_l = key.l.data() + pos;
                ctx.sidechain_r = key.r.data() + pos;
            }
            proc.process(ctx);
        };
        run(*dev, a_l, a_r, out_l, out_r);
        run(ref, b_l, b_r, ref_l, ref_r);
        pos += n;
    }
    const bool separate = !(c.in_place || c.null_input);
    const std::vector<float>& got_l = separate ? out_l : a_l;
    const std::vector<float>& got_r = separate ? out_r : a_r;
    const std::vector<float>& want_l = separate ? ref_l : b_l;
    const std::vector<float>& want_r = separate ? ref_r : b_r;
    CHECK(std::memcmp(got_l.data(), want_l.data(), kFrames * sizeof(float)) == 0);
    CHECK(std::memcmp(got_r.data(), want_r.data(), kFrames * sizeof(float)) == 0);
}

} // namespace

TEST_CASE("Bus Compressor: the output is bit-identical to the processor before the telemetry", "[compressor]") {
    const std::array<float, 7> defaults{{0.62F, 0.35F, 0.30F, 0.35F, 0.15F, 1.0F, 1.0F}};
    const std::array<float, 7> heavy{{0.2F, 1.0F, 0.02F, 0.15F, 0.6F, 1.0F, 1.0F}};
    const std::array<float, 7> parallel{{0.35F, 0.75F, 0.12F, 0.20F, 0.40F, 0.0F, 0.5F}};
    const std::array<float, 7> no_limit{{0.5F, 0.6F, 0.4F, 0.6F, 0.9F, 0.0F, 0.8F}};
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        for (const auto& params : {defaults, heavy, parallel, no_limit}) {
            for (const bool keyed : {false, true}) {
                for (int layout = 0; layout < 3; ++layout) {
                    INFO("rate " << rate << " keyed " << keyed << " layout " << layout << " threshold " << params[0]);
                    compare(Case{params, keyed, layout == 1, layout == 2}, rate, layout == 0 ? heavy : parallel);
                }
            }
        }
    }
}

TEST_CASE("Bus Compressor: telemetry tells the compressor, the soft limiter and the sidechain apart",
          "[compressor]") {
    constexpr double kRate = 48000.0;
    auto dev = std::make_unique<Comp>();
    dev->activate(kRate, 512);
    // -24 dB threshold, 20:1, no makeup, limiter off, fully wet
    dev->set_param_normalized(Comp::ThresholdDb, Comp::threshold_normalized(-24.0F));
    dev->set_param_normalized(Comp::Ratio, 1.0F);
    dev->set_param_normalized(Comp::AttackMs, 0.0F);
    dev->set_param_normalized(Comp::MakeupDb, 0.0F);
    dev->set_param_normalized(Comp::SoftLimiter, 0.0F);
    dev->set_param_normalized(Comp::Mix, 1.0F);
    std::vector<float> l(512);
    std::vector<float> r(512);
    std::vector<float> kl(512, 0.0F);
    std::vector<float> kr(512, 0.0F);
    const auto run = [&](float amplitude, int blocks, bool keyed) {
        static std::size_t t = 0;
        for (int b = 0; b < blocks; ++b) {
            for (std::size_t i = 0; i < 512; ++i, ++t) {
                l[i] = r[i] = amplitude * static_cast<float>(std::sin(2.0 * std::numbers::pi * 200.0 * static_cast<double>(t) / kRate));
            }
            audio::ProcessContext ctx{};
            ctx.nframes = 512;
            ctx.sample_rate = kRate;
            ctx.in_l = ctx.out_l = l.data();
            ctx.in_r = ctx.out_r = r.data();
            if (keyed) {
                ctx.sidechain_l = kl.data();
                ctx.sidechain_r = kr.data();
            }
            dev->process(ctx);
        }
    };
    run(0.5F, 20, false); // ~ -6 dBFS: about 18 dB over the threshold (the attack settles first)
    dev->update_analysis();
    dev->request_reset();
    run(0.5F, 200, false);
    dev->update_analysis();
    const auto& r1 = dev->analyzer().readings();
    CHECK(r1.max_compressor_db < -12.0F);
    CHECK(r1.max_limiter_db == 0.0F);
    CHECK_FALSE(r1.limiter_on);
    CHECK_FALSE(r1.keyed);
    CHECK(r1.input.hold_db == Approx(-6.0).margin(0.2));
    CHECK(r1.max_output_peak_db < -15.0F);
    CHECK(r1.slices > 0U);

    // the soft limiter with makeup: its own reduction, apart from the compressor's
    dev->set_param_normalized(Comp::MakeupDb, 1.0F); // +24 dB
    dev->set_param_normalized(Comp::SoftLimiter, 1.0F);
    dev->request_reset();
    run(0.5F, 200, false);
    dev->update_analysis();
    const auto& r2 = dev->analyzer().readings();
    CHECK(r2.limiter_on);
    CHECK(r2.max_limiter_db < -1.0F);
    CHECK(r2.max_output_peak_db <= 0.0F); // tanh never reaches full scale
    CHECK(r2.max_output_true_peak_db >= r2.max_output_peak_db - 0.01F);
    CHECK(std::isfinite(r2.momentary_lufs));

    // a silent sidechain key: the detector follows it, so nothing is reduced
    dev->set_param_normalized(Comp::MakeupDb, 0.0F);
    dev->set_param_normalized(Comp::SoftLimiter, 0.0F);
    run(0.5F, 200, true);
    dev->update_analysis(); // the host pumps every frame: a reset clears what was read before it
    dev->request_reset();
    run(0.5F, 40, true);
    dev->update_analysis();
    const auto& r3 = dev->analyzer().readings();
    CHECK(r3.keyed);
    CHECK(r3.max_compressor_db == 0.0F);
    CHECK(r3.compressor.db == Approx(0.0).margin(0.01));
}

TEST_CASE("Bus Compressor: the static curve the editor draws matches the processor", "[compressor]") {
    constexpr double kRate = 48000.0;
    for (const float makeup_n : {0.0F, 0.25F}) {
        for (const float mix : {1.0F, 0.5F}) {
            for (const bool limiter : {false, true}) {
                auto dev = std::make_unique<Comp>();
                dev->activate(kRate, 512);
                dev->set_param_normalized(Comp::ThresholdDb, Comp::threshold_normalized(-20.0F));
                dev->set_param_normalized(Comp::Ratio, Comp::ratio_normalized(4.0F));
                dev->set_param_normalized(Comp::MakeupDb, makeup_n);
                dev->set_param_normalized(Comp::SoftLimiter, limiter ? 1.0F : 0.0F);
                dev->set_param_normalized(Comp::Mix, mix);
                // a steady DC level settles the envelope exactly at it
                std::vector<float> l(4800, 0.25F); // -12 dBFS
                std::vector<float> r(4800, 0.25F);
                audio::ProcessContext ctx{};
                ctx.nframes = 4800;
                ctx.sample_rate = kRate;
                ctx.in_l = ctx.out_l = l.data();
                ctx.in_r = ctx.out_r = r.data();
                for (int i = 0; i < 20; ++i) {
                    std::fill(l.begin(), l.end(), 0.25F);
                    std::fill(r.begin(), r.end(), 0.25F);
                    dev->process(ctx);
                }
                const float out_db = 20.0F * std::log10(l.back());
                const float expect = Comp::output_level_db(20.0F * std::log10(0.25F), -20.0F,
                                                           Comp::ratio_for(Comp::ratio_normalized(4.0F)),
                                                           Comp::makeup_db_for(makeup_n), limiter, mix);
                INFO("makeup " << makeup_n << " mix " << mix << " limiter " << limiter);
                CHECK(out_db == Approx(expect).margin(0.05));
            }
        }
    }
}

TEST_CASE("Editor frame: bypass and the A/B setting are saved with the project; old files load", "[frame]") {
    core::ProjectModel project = core::make_empty_project();
    core::DeviceInstanceModel dev;
    dev.instance_id = 9;
    dev.plugin_id = "baccan.compressor";
    dev.params = {{0, 0.25F}};
    dev.bypassed = true;
    dev.compare_params = {{0, 0.75F}, {1, 0.5F}};
    dev.compare_slot = 'B';
    project.tracks.front().inserts[0] = dev;
    const auto back = core::project_from_json_string(core::project_to_json_string(project));
    REQUIRE(back.has_value());
    REQUIRE(back->tracks.front().inserts[0].has_value());
    CHECK(*back->tracks.front().inserts[0] == dev);
    // A device saved before stage 3 has neither: on, setting A, nothing stored for B.
    core::DeviceInstanceModel plain = dev;
    plain.bypassed = false;
    plain.compare_params.clear();
    plain.compare_slot = 'A';
    project.tracks.front().inserts[0] = plain;
    const std::string old_text = core::project_to_json_string(project);
    CHECK(old_text.find("bypassed") == std::string::npos);
    CHECK(old_text.find("\"compare\"") == std::string::npos);
    const auto old = core::project_from_json_string(old_text);
    REQUIRE(old.has_value());
    CHECK(*old->tracks.front().inserts[0] == plain);
}
