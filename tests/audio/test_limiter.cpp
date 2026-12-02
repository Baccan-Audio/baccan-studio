// The Baccan Limiter (baccan.limiter): the ceiling is never passed on hard signals (sample peak
// exactly, true peak within the stated tolerance), the latency it reports is the delay it adds,
// the block size changes nothing, quiet audio passes bit for bit, the release behaves as the user
// guide says, a steady tone does not pump, process() never allocates, and the device saves, loads,
// describes itself and keeps Randomise away from its levels.
#include "audio/audio_engine.hpp"
#include "audio/channel_strip.hpp"
#include "audio/device_editing.hpp"
#include "audio/rt_alloc_guard.hpp"
#include "baccan_fx/limiter.hpp"
#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"
#include "core/true_peak.hpp"
#include "plugins/plugin_scanner.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

using namespace baccan;
using Catch::Approx;
using Lim = fx::BaccanLimiter;

namespace {

struct Stereo {
    std::vector<float> l;
    std::vector<float> r;
};

/// Runs `dev` over `in` in blocks cycling through `blocks`; separate input and output buffers, or
/// in place, or (mono) one buffer for both channels.
enum class Layout { Separate, InPlace, OneBuffer };

Stereo run(Lim& dev, const Stereo& in, double rate, const std::vector<std::uint32_t>& blocks,
           Layout layout = Layout::Separate) {
    const std::size_t n = in.l.size();
    Stereo out{std::vector<float>(n), std::vector<float>(n)};
    Stereo work = in;
    std::size_t pos = 0;
    std::size_t k = 0;
    while (pos < n) {
        const auto frames = static_cast<std::uint32_t>(std::min<std::size_t>(blocks[k++ % blocks.size()], n - pos));
        audio::ProcessContext ctx{};
        ctx.nframes = frames;
        ctx.sample_rate = rate;
        switch (layout) {
        case Layout::Separate:
            ctx.in_l = in.l.data() + pos;
            ctx.in_r = in.r.data() + pos;
            ctx.out_l = out.l.data() + pos;
            ctx.out_r = out.r.data() + pos;
            break;
        case Layout::InPlace:
            ctx.in_l = ctx.out_l = work.l.data() + pos;
            ctx.in_r = ctx.out_r = work.r.data() + pos;
            break;
        case Layout::OneBuffer:
            ctx.in_l = ctx.in_r = ctx.out_l = ctx.out_r = work.l.data() + pos;
            break;
        }
        dev.process(ctx);
        pos += frames;
    }
    if (layout == Layout::InPlace) {
        return work;
    }
    if (layout == Layout::OneBuffer) {
        return {work.l, work.l};
    }
    return out;
}

std::unique_ptr<Lim> make(double rate, float ceiling_db = -1.0F) {
    auto dev = std::make_unique<Lim>();
    dev->set_param_normalized(Lim::Ceiling, Lim::ceiling_normalized(ceiling_db));
    dev->activate(rate, 4096);
    return dev;
}

float sample_peak(const std::vector<float>& x) {
    float p = 0.0F;
    for (const float v : x) {
        p = std::max(p, std::fabs(v));
    }
    return p;
}

/// True peak with the 4x detector the meters use (ITU-R BS.1770 style). No zeros are appended: the
/// buffer ends in the middle of the signal, and a cut to silence there would be a step the limiter
/// never saw.
double true_peak(const std::vector<float>& x) {
    core::TruePeakDetector tp;
    double p = 0.0;
    for (const float v : x) {
        p = std::max(p, tp.push(v));
    }
    return p;
}

/// A finer reference: 32 points between every two loud samples, from a 128-tap Kaiser-windowed sinc.
double fine_true_peak(const std::vector<float>& x, float above) {
    constexpr int kHalf = 64;
    constexpr int kSteps = 32;
    const auto bessel0 = [](double v) {
        double sum = 1.0;
        double term = 1.0;
        for (int k = 1; k < 30; ++k) {
            term *= (v / (2.0 * k)) * (v / (2.0 * k));
            sum += term;
        }
        return sum;
    };
    constexpr double kBeta = 9.0;
    const double norm = bessel0(kBeta);
    static std::vector<double> table; // [step][tap]
    if (table.empty()) {
        for (int s = 0; s < kSteps; ++s) {
            const double t = static_cast<double>(s) / kSteps;
            for (int k = -kHalf + 1; k <= kHalf; ++k) {
                const double d = t - k;
                const double sinc = d == 0.0 ? 1.0 : std::sin(std::numbers::pi * d) / (std::numbers::pi * d);
                const double r = d / kHalf;
                table.push_back(std::fabs(r) < 1.0 ? sinc * bessel0(kBeta * std::sqrt(1.0 - r * r)) / norm : 0.0);
            }
        }
    }
    double best = 0.0;
    const auto n = static_cast<int>(x.size());
    for (int i = kHalf; i + kHalf < n; ++i) {
        if (std::max(std::fabs(x[static_cast<std::size_t>(i)]), std::fabs(x[static_cast<std::size_t>(i + 1)])) < above) {
            continue;
        }
        for (int s = 1; s < kSteps; ++s) {
            const double* h = table.data() + static_cast<std::size_t>(s) * (2 * kHalf);
            const float* xs = x.data() + (i - kHalf + 1);
            double acc = 0.0;
            for (int k = 0; k < 2 * kHalf; ++k) {
                acc += static_cast<double>(xs[k]) * h[k];
            }
            best = std::max(best, std::fabs(acc));
        }
    }
    return best;
}

double db(double lin) { return 20.0 * std::log10(std::max(lin, 1e-12)); }

/// The hard signals of the brief, `seconds` long at `rate`.
Stereo signal(int which, double rate, double seconds, bool stereo) {
    const auto n = static_cast<std::size_t>(rate * seconds);
    Stereo s{std::vector<float>(n), std::vector<float>(n)};
    std::uint32_t seed = 2024U + static_cast<std::uint32_t>(which);
    const auto noise = [&seed] {
        seed = seed * 1664525U + 1013904223U;
        return static_cast<double>(seed >> 8U) / 8388608.0 - 1.0;
    };
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / rate;
        double l = 0.0;
        double r = 0.0;
        switch (which) {
        case 0: // full-scale square wave, 100 Hz and 1 kHz halves
            l = (std::sin(2.0 * std::numbers::pi * (t < seconds / 2 ? 100.0 : 1000.0) * t) >= 0.0) ? 1.0 : -1.0;
            r = (std::sin(2.0 * std::numbers::pi * 330.0 * t) >= 0.0) ? 1.0 : -1.0;
            break;
        case 1: { // +6 dB sine bursts of 50 Hz, 1 kHz, 5 kHz, 15 kHz (40 ms on, 40 ms off)
            const std::array<double, 4> hz{{50.0, 1000.0, 5000.0, 15000.0}};
            const auto slot = static_cast<std::size_t>(t / 0.08);
            const bool on = std::fmod(t, 0.08) < 0.04;
            const double f = std::min(hz[slot % 4], rate * 0.45);
            l = on ? 2.0 * std::sin(2.0 * std::numbers::pi * f * t) : 0.0;
            r = on ? 2.0 * std::sin(2.0 * std::numbers::pi * f * t + 1.0) : 0.0;
            break;
        }
        case 2: { // inter-sample peaks: fs/4 at 45 degrees, samples at +-1.0, true peak +3 dB
            const double v = std::sin(std::numbers::pi * 0.5 * static_cast<double>(i) + std::numbers::pi * 0.25) /
                             std::sin(std::numbers::pi * 0.25);
            l = v;
            r = -v;
            break;
        }
        default: // white noise at +12 dB (peaks at 4.0)
            l = 4.0 * noise();
            r = 4.0 * noise();
            break;
        }
        s.l[i] = static_cast<float>(l);
        s.r[i] = static_cast<float>(stereo ? r : l);
    }
    return s;
}

const char* kSignalNames[] = {"square", "sine bursts", "fs/4 at 45 degrees", "noise +12 dB"};

} // namespace

TEST_CASE("Limiter: the ceiling holds on hard signals, every rate, block size and layout", "[limiter]") {
    double worst_tp_db = -100.0;               // output true peak above the ceiling, 4x detector
    std::array<double, 4> worst_4x{{-100.0, -100.0, -100.0, -100.0}};  // per signal
    std::array<double, 4> worst_fine{{-100.0, -100.0, -100.0, -100.0}}; // the same, 32x reference (48 kHz)
    std::array<double, 4> input_gap{{0.0, 0.0, 0.0, 0.0}}; // 32x minus 4x on the input itself
    for (const double rate : {44100.0, 48000.0, 96000.0, 192000.0}) {
        for (int which = 0; which < 4; ++which) {
            for (const bool stereo : {false, true}) {
                for (const float ceiling : {-1.0F, -0.1F, -6.0F}) {
                    const std::vector<std::vector<std::uint32_t>> patterns{{512}, {1, 37, 4096, 64}};
                    for (std::size_t p = 0; p < patterns.size(); ++p) {
                        INFO(kSignalNames[which] << " at " << rate << " Hz, " << (stereo ? "stereo" : "mono")
                                                 << ", ceiling " << ceiling << ", blocks " << p);
                        auto dev = make(rate, ceiling);
                        const Stereo in = signal(which, rate, 0.5, stereo);
                        const Stereo out = run(*dev, in, rate, patterns[p]);
                        const float limit = Lim::gain_for_db(ceiling);
                        CHECK(sample_peak(out.l) <= limit);
                        CHECK(sample_peak(out.r) <= limit);
                        const double tp = std::max(true_peak(out.l), true_peak(out.r));
                        worst_tp_db = std::max(worst_tp_db, db(tp) - ceiling);
                        worst_4x[static_cast<std::size_t>(which)] =
                            std::max(worst_4x[static_cast<std::size_t>(which)], db(tp) - ceiling);
                        CHECK(db(tp) <= ceiling + fx::LimiterAnalyzer::kOverToleranceDb);
                        if (p == 0 && rate == 48000.0) {
                            const double fine = std::max(fine_true_peak(out.l, limit * 0.5F),
                                                         fine_true_peak(out.r, limit * 0.5F));
                            const auto w = static_cast<std::size_t>(which);
                            worst_fine[w] = std::max(worst_fine[w], db(fine) - ceiling);
                            const double in_4x = std::max(true_peak(in.l), true_peak(in.r));
                            const double in_fine = std::max(fine_true_peak(in.l, 0.25F), fine_true_peak(in.r, 0.25F));
                            input_gap[w] = std::max(input_gap[w], db(in_fine) - db(in_4x));
                        }
                        // the safety stage never had to act, and the readings say the ceiling held
                        dev->update_analysis();
                        CHECK(dev->analyzer().readings().safety_clips == 0U);
                        CHECK(dev->analyzer().readings().overs == 0U);
                        CHECK(dev->analyzer().readings().max_reduction_db < -0.5F);
                    }
                }
            }
        }
    }
    for (std::size_t w = 0; w < 4; ++w) {
        std::printf("limiter: %-20s output true peak above the ceiling: %+.3f dB (4x), %+.3f dB (32x reference at "
                    "48 kHz); the input's own 32x-over-4x excess: %.3f dB\n",
                    kSignalNames[w], worst_4x[w], worst_fine[w], input_gap[w]);
    }
    CHECK(worst_tp_db <= fx::LimiterAnalyzer::kOverToleranceDb);
}

TEST_CASE("Limiter: moving the ceiling while it limits keeps every sample under the ceiling it was held to",
          "[limiter]") {
    constexpr double kRate = 48000.0;
    for (const bool steps : {false, true}) {
        for (int which : {1, 3}) {
            INFO(kSignalNames[which] << (steps ? ", 0.1 dB a block" : ", one jump"));
            auto dev = make(kRate, -1.0F);
            const Stereo in = signal(which, kRate, 1.5, true);
            const std::size_t n = in.l.size();
            Stereo out{std::vector<float>(n), std::vector<float>(n)};
            constexpr std::uint32_t kBlock = 128;
            float ceiling = -1.0F;
            for (std::size_t pos = 0; pos < n; pos += kBlock) {
                const double t = static_cast<double>(pos) / kRate;
                const float target = t < 0.4 ? -1.0F : (t < 0.9 ? -6.0F : -1.0F);
                ceiling = steps ? (ceiling < target ? std::min(target, ceiling + 0.1F) : std::max(target, ceiling - 0.1F))
                                : target;
                dev->set_param_normalized(Lim::Ceiling, Lim::ceiling_normalized(ceiling));
                audio::ProcessContext ctx{};
                ctx.nframes = static_cast<std::uint32_t>(std::min<std::size_t>(kBlock, n - pos));
                ctx.sample_rate = kRate;
                ctx.in_l = in.l.data() + pos;
                ctx.in_r = in.r.data() + pos;
                ctx.out_l = out.l.data() + pos;
                ctx.out_r = out.r.data() + pos;
                dev->process(ctx);
            }
            // never above the highest ceiling of the run; under the low one once it has settled
            CHECK(sample_peak(out.l) <= Lim::gain_for_db(-1.0F));
            const auto settled_from = static_cast<std::ptrdiff_t>(0.6 * kRate);
            const auto settled_to = static_cast<std::ptrdiff_t>(0.9 * kRate);
            const std::vector<float> low(out.l.begin() + settled_from, out.l.begin() + settled_to);
            CHECK(sample_peak(low) <= Lim::gain_for_db(-6.0F));
            dev->update_analysis();
            CHECK(dev->analyzer().readings().safety_clips == 0U);
            CHECK(dev->analyzer().readings().overs == 0U);
        }
    }
}

TEST_CASE("Limiter: mono through one buffer and in place gives the same result", "[limiter]") {
    constexpr double kRate = 48000.0;
    const Stereo in = signal(3, kRate, 0.3, false);
    auto a = make(kRate);
    auto b = make(kRate);
    auto c = make(kRate);
    const Stereo sep = run(*a, in, kRate, {256});
    const Stereo one = run(*b, in, kRate, {256}, Layout::OneBuffer);
    const Stereo inplace = run(*c, in, kRate, {256}, Layout::InPlace);
    CHECK(std::memcmp(sep.l.data(), one.l.data(), sep.l.size() * sizeof(float)) == 0);
    CHECK(std::memcmp(sep.l.data(), inplace.l.data(), sep.l.size() * sizeof(float)) == 0);
    CHECK(std::memcmp(sep.l.data(), sep.r.data(), sep.l.size() * sizeof(float)) == 0);
}

TEST_CASE("Limiter: an impulse comes out exactly latency_samples() later; the look-ahead sets it", "[limiter]") {
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        for (const float ms : {1.0F, 1.5F, 3.2F, 5.0F}) {
            auto dev = make(rate);
            dev->set_param_normalized(Lim::Lookahead, Lim::lookahead_normalized(ms));
            const std::uint32_t latency = dev->latency_samples();
            INFO(rate << " Hz, " << ms << " ms");
            CHECK(latency == static_cast<std::uint32_t>(std::lround(ms * 0.001 * rate)));
            Stereo in{std::vector<float>(4096, 0.0F), std::vector<float>(4096, 0.0F)};
            in.l[100] = 0.25F;
            in.r[100] = -0.125F;
            const Stereo out = run(*dev, in, rate, {128});
            for (std::size_t i = 0; i < out.l.size(); ++i) {
                const bool at = i == 100U + latency;
                CHECK(out.l[i] == (at ? 0.25F : 0.0F));
                CHECK(out.r[i] == (at ? -0.125F : 0.0F));
            }
        }
    }
    // The default is 1.5 ms; the range 1 to 5 ms.
    Lim dev;
    dev.activate(48000.0, 512);
    CHECK(dev.latency_samples() == 72U);
    dev.set_param_normalized(Lim::Lookahead, 1.0F);
    CHECK(dev.latency_samples() == 240U);
    dev.set_param_normalized(Lim::Lookahead, 0.0F);
    CHECK(dev.latency_samples() == 48U);
}

TEST_CASE("Limiter: the block size does not change a single sample", "[limiter]") {
    constexpr double kRate = 48000.0;
    for (int which = 0; which < 4; ++which) {
        const Stereo in = signal(which, kRate, 0.4, true);
        std::vector<Stereo> results;
        for (const std::vector<std::uint32_t>& blocks :
             {std::vector<std::uint32_t>{1}, std::vector<std::uint32_t>{64}, std::vector<std::uint32_t>{4096},
              std::vector<std::uint32_t>{3, 511, 17, 1024}}) {
            auto dev = make(kRate);
            dev->set_param_normalized(Lim::InputGain, Lim::input_gain_normalized(4.0F));
            dev->set_param_normalized(Lim::StereoLink, 0.6F);
            results.push_back(run(*dev, in, kRate, blocks));
        }
        for (std::size_t i = 1; i < results.size(); ++i) {
            INFO(kSignalNames[which] << " pattern " << i);
            CHECK(std::memcmp(results[0].l.data(), results[i].l.data(), results[0].l.size() * sizeof(float)) == 0);
            CHECK(std::memcmp(results[0].r.data(), results[i].r.data(), results[0].r.size() * sizeof(float)) == 0);
        }
    }
}

TEST_CASE("Limiter: below the ceiling the output is the delayed input, bit for bit", "[limiter]") {
    constexpr double kRate = 48000.0;
    const std::size_t n = 48000;
    Stereo in{std::vector<float>(n), std::vector<float>(n)};
    std::uint32_t seed = 7U;
    for (std::size_t i = 0; i < n; ++i) {
        seed = seed * 1664525U + 1013904223U;
        const double t = static_cast<double>(i) / kRate;
        const double hiss = (static_cast<double>(seed >> 8U) / 8388608.0 - 1.0) * 0.05;
        in.l[i] = static_cast<float>(0.4 * std::sin(2.0 * std::numbers::pi * 220.0 * t) + hiss);
        in.r[i] = static_cast<float>(0.35 * std::sin(2.0 * std::numbers::pi * 330.0 * t) - hiss);
    }
    REQUIRE(db(std::max(true_peak(in.l), true_peak(in.r))) < -1.5);
    for (const float ms : {1.0F, 1.5F, 5.0F}) {
        auto dev = make(kRate);
        dev->set_param_normalized(Lim::Lookahead, Lim::lookahead_normalized(ms));
        const std::uint32_t d = dev->latency_samples();
        const Stereo out = run(*dev, in, kRate, {300});
        for (std::size_t i = 0; i < d; ++i) {
            CHECK(out.l[i] == 0.0F);
        }
        CHECK(std::memcmp(out.l.data() + d, in.l.data(), (n - d) * sizeof(float)) == 0);
        CHECK(std::memcmp(out.r.data() + d, in.r.data(), (n - d) * sizeof(float)) == 0);
    }

    // After a loud passage it returns to exact transparency once released (1.5 s after it with the
    // default 100 ms release: the gain lands on exactly 1.0 within 0.0001 dB).
    auto dev = make(kRate);
    Stereo loud{std::vector<float>(3 * n), std::vector<float>(3 * n)};
    for (std::size_t i = 0; i < 3 * n; ++i) {
        loud.l[i] = in.l[i % n] * (i < 4800 ? 6.0F : 1.0F);
        loud.r[i] = in.r[i % n] * (i < 4800 ? 6.0F : 1.0F);
    }
    const Stereo out = run(*dev, loud, kRate, {256});
    const std::uint32_t d = dev->latency_samples();
    CHECK(sample_peak(std::vector<float>(out.l.begin(), out.l.begin() + 9600)) <= Lim::gain_for_db(-1.0F));
    const std::size_t from = 4800 + 72000;
    CHECK(std::memcmp(out.l.data() + from + d, loud.l.data() + from, (3 * n - from - d) * sizeof(float)) == 0);
    CHECK(std::memcmp(out.r.data() + from + d, loud.r.data() + from, (3 * n - from - d) * sizeof(float)) == 0);
}

namespace {

/// The gain the limiter applies, sample by sample, on a DC input: `loud` for `loud_frames`, then
/// `quiet` (DC passes the true-peak detector unchanged once it settles, so the gain is out / in).
std::vector<float> dc_gain(Lim& dev, double rate, float loud, std::size_t loud_frames, float quiet, std::size_t total) {
    Stereo in{std::vector<float>(total, quiet), std::vector<float>(total, quiet)};
    for (std::size_t i = 0; i < loud_frames; ++i) {
        in.l[i] = in.r[i] = loud;
    }
    const Stereo out = run(dev, in, rate, {256});
    const std::uint32_t d = dev.latency_samples();
    std::vector<float> gain(total - d);
    for (std::size_t i = 0; i + d < total; ++i) {
        gain[i] = out.l[i + d] / in.l[i];
    }
    return gain;
}

float gain_db(float g) { return 20.0F * std::log10(g); }

} // namespace

TEST_CASE("Limiter: release, hold and Auto behave as documented", "[limiter]") {
    constexpr double kRate = 48000.0;
    constexpr std::size_t kLoud = 4800; // 100 ms at +12 dB against a -1 dB ceiling
    const auto at_ms = [](double ms) { return static_cast<std::size_t>(ms * 48.0); };

    // Manual release 100 ms: the reduction holds for 10 ms after the peak has gone, then returns
    // along an exponential in dB with a 100 ms time constant, and ends exactly at unity.
    auto manual = make(kRate);
    manual->set_param_normalized(Lim::AutoRelease, 0.0F);
    manual->set_param_normalized(Lim::Release, Lim::release_normalized(100.0F));
    const std::vector<float> g = dc_gain(*manual, kRate, 4.0F, kLoud, 0.1F, 96000);
    // 4.0 against -1 dBTP is 13.04 dB of reduction; the steps into and out of the loud part ring a
    // little higher between the samples (the true peak), so the deepest point is at the end.
    float deepest = 0.0F;
    for (std::size_t i = 0; i < kLoud + 480; ++i) {
        deepest = std::min(deepest, gain_db(g[i]));
    }
    CHECK(gain_db(g[kLoud - 100]) <= -13.0F);
    CHECK(deepest >= -14.5F);
    // The window (look-ahead + 2) passes, then the hold: still fully down 8 ms after the peak.
    CHECK(gain_db(g[kLoud + at_ms(8.0)]) == Approx(deepest).margin(0.05F));
    // One time constant after the hold: about 37 % of the reduction is left.
    const float after_tau = gain_db(g[kLoud + at_ms(1.5 + 10.0 + 100.0)]);
    CHECK(after_tau / deepest == Approx(0.37F).margin(0.05F));
    // Five time constants: almost nothing; a second later: exactly nothing.
    CHECK(gain_db(g[kLoud + at_ms(12.0 + 500.0)]) > -0.1F);
    CHECK(g[kLoud + at_ms(1500.0)] == 1.0F);
    // The gain never rises before the hold ends (no pumping between close peaks).
    for (std::size_t i = kLoud + 100; i < kLoud + at_ms(10.0); ++i) {
        CHECK(gain_db(g[i]) <= deepest + 0.05F);
    }

    // Auto: a short peak (5 ms) recovers much faster than with the same manual release...
    auto auto_short = make(kRate);
    auto manual_short = make(kRate);
    manual_short->set_param_normalized(Lim::AutoRelease, 0.0F);
    const std::vector<float> a = dc_gain(*auto_short, kRate, 4.0F, 240, 0.1F, 48000);
    const std::vector<float> m = dc_gain(*manual_short, kRate, 4.0F, 240, 0.1F, 48000);
    const std::size_t probe = 240 + at_ms(12.0 + 50.0);
    CHECK(gain_db(a[probe]) > gain_db(m[probe]) + 2.0F);
    CHECK(gain_db(a[probe]) > -2.5F);
    // ...while after a sustained passage (2 s) it releases at the release time, like manual.
    auto auto_long = make(kRate);
    const std::vector<float> s = dc_gain(*auto_long, kRate, 4.0F, 96000, 0.1F, 240000);
    CHECK(gain_db(s[96000 + at_ms(12.0 + 50.0)]) < -4.0F);
    CHECK(s[96000 + at_ms(2000.0)] == 1.0F);
}

TEST_CASE("Limiter: a steady loud tone does not pump", "[limiter]") {
    constexpr double kRate = 48000.0;
    for (const double hz : {50.0, 100.0, 1000.0}) {
        for (const bool automatic : {true, false}) {
            INFO(hz << " Hz, auto " << automatic);
            auto dev = make(kRate);
            dev->set_param_normalized(Lim::AutoRelease, automatic ? 1.0F : 0.0F);
            const std::size_t n = 48000;
            Stereo in{std::vector<float>(n), std::vector<float>(n)};
            for (std::size_t i = 0; i < n; ++i) {
                in.l[i] = in.r[i] = static_cast<float>(2.0 * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / kRate));
            }
            (void)run(*dev, in, kRate, {512});
            // the gain over the last 200 ms, from the close-up tap
            std::vector<fx::LimiterCloseUpTap::Frame> frames(9600);
            const std::size_t got = dev->closeup().read_ending_at(dev->closeup().written(), frames.data(), frames.size());
            REQUIRE(got == frames.size());
            float lo = 1.0F;
            float hi = 0.0F;
            for (const auto& f : frames) {
                lo = std::min(lo, f.gain[0]);
                hi = std::max(hi, f.gain[0]);
            }
            CHECK(gain_db(lo) < -6.0F);
            CHECK(gain_db(hi) - gain_db(lo) < 0.1F); // ripple of the gain on a steady tone
        }
    }
}

TEST_CASE("Limiter: stereo link from independent to fully linked", "[limiter]") {
    constexpr double kRate = 48000.0;
    const std::size_t n = 24000;
    Stereo in{std::vector<float>(n), std::vector<float>(n)};
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / kRate;
        in.l[i] = static_cast<float>(2.0 * std::sin(2.0 * std::numbers::pi * 200.0 * t)); // +6 dB
        in.r[i] = static_cast<float>(0.25 * std::sin(2.0 * std::numbers::pi * 300.0 * t)); // -12 dB
    }
    const auto right_gain_db = [&](float link) {
        auto dev = make(kRate);
        dev->set_param_normalized(Lim::StereoLink, link);
        (void)run(*dev, in, kRate, {512});
        std::vector<fx::LimiterCloseUpTap::Frame> frames(2400);
        (void)dev->closeup().read_ending_at(dev->closeup().written(), frames.data(), frames.size());
        return gain_db(frames.back().gain[1]);
    };
    CHECK(right_gain_db(0.0F) == 0.0F);                   // the quiet side untouched
    CHECK(right_gain_db(1.0F) == Approx(-7.0F).margin(0.3F)); // follows the loud side
    const float half = right_gain_db(0.5F);
    CHECK(half == Approx(-3.5F).margin(0.3F));
}

TEST_CASE("Limiter: silence stays exact zero and Input Gain pushes into the ceiling", "[limiter]") {
    constexpr double kRate = 48000.0;
    auto dev = make(kRate);
    Stereo quiet{std::vector<float>(96000, 0.0F), std::vector<float>(96000, 0.0F)};
    const Stereo out = run(*dev, quiet, kRate, {512});
    CHECK(sample_peak(out.l) == 0.0F);
    // +12 dB on a -6 dBFS tone: the output sits at the ceiling (about 7 dB of reduction)
    dev->set_param_normalized(Lim::InputGain, Lim::input_gain_normalized(12.0F));
    Stereo tone{std::vector<float>(48000), std::vector<float>(48000)};
    for (std::size_t i = 0; i < tone.l.size(); ++i) {
        tone.l[i] = tone.r[i] = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * 440.0 * static_cast<double>(i) / kRate));
    }
    const Stereo loud = run(*dev, tone, kRate, {512});
    const std::vector<float> tail(loud.l.end() - 4800, loud.l.end());
    CHECK(db(sample_peak(tail)) == Approx(-1.0).margin(0.05));
    dev->update_analysis();
    CHECK(dev->analyzer().readings().reduction.hold_db == Approx(-7.0F).margin(0.2F));
}

TEST_CASE("Limiter: process and parameter changes never allocate", "[limiter][rt]") {
#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__) && !defined(__clang__)
    audio::reset_rt_alloc_violations();
    {
        const audio::ScopedRtAudioGuard guard;
        const auto probe = std::make_unique<std::vector<float>>(64);
        CHECK(probe->size() == 64);
    }
    REQUIRE(audio::rt_alloc_violations() > 0);
#endif
    constexpr double kRate = 48000.0;
    auto dev = make(kRate);
    const Stereo in = signal(3, kRate, 0.1, true);
    std::vector<float> out_l(in.l.size());
    std::vector<float> out_r(in.r.size());
    audio::reset_rt_alloc_violations();
    {
        const audio::ScopedRtAudioGuard guard;
        for (int block = 0; block < 32; ++block) {
            for (std::uint32_t p = 0; p < dev->param_count(); ++p) {
                dev->set_param_normalized(p, (block % 3) == 0 ? 1.0F : 0.3F); // the look-ahead too
            }
            audio::ProcessContext ctx{};
            ctx.nframes = static_cast<std::uint32_t>(in.l.size());
            ctx.sample_rate = kRate;
            ctx.in_l = in.l.data();
            ctx.in_r = in.r.data();
            ctx.out_l = out_l.data();
            ctx.out_r = out_r.data();
            dev->process(ctx);
        }
        dev->reset();
    }
    CHECK(audio::rt_alloc_violations() == 0);
    audio::reset_rt_alloc_violations();
}

TEST_CASE("Limiter: self-description, presets, catalog and Randomise", "[limiter]") {
    Lim dev;
    REQUIRE(dev.param_count() == Lim::ParamCount);
    for (std::uint32_t i = 0; i < dev.param_count(); ++i) {
        const audio::ParamInfo info = dev.param_info(i);
        CHECK(info.id == i);
        CHECK(std::strlen(info.name) > 0);
        CHECK(std::strlen(info.group) > 0);
        CHECK(info.default_normalized >= 0.0F);
        CHECK(info.default_normalized <= 1.0F);
        CHECK(dev.get_param_normalized(i) == info.default_normalized);
        char text[48];
        dev.format_param(i, info.default_normalized, text, sizeof text);
        CHECK(std::strlen(text) > 0);
    }
    char text[48];
    dev.format_param(Lim::Ceiling, dev.param_info(Lim::Ceiling).default_normalized, text, sizeof text);
    CHECK(std::string(text) == "-1.0 dBTP");
    dev.format_param(Lim::Lookahead, dev.param_info(Lim::Lookahead).default_normalized, text, sizeof text);
    CHECK(std::string(text) == "1.5 ms");
    dev.format_param(Lim::Release, dev.param_info(Lim::Release).default_normalized, text, sizeof text);
    CHECK(std::string(text) == "100 ms");
    dev.format_param(Lim::InputGain, 0.0F, text, sizeof text);
    CHECK(std::string(text) == "+0.0 dB");

    const std::vector<std::string> names{"Transparent Master", "Streaming (-1 dBTP)", "Loud Master", "Drum Catch",
                                         "Vocal Safety"};
    REQUIRE(dev.preset_count() == names.size());
    for (std::uint32_t p = 0; p < dev.preset_count(); ++p) {
        CHECK(dev.preset_name(p) == names[p]);
        REQUIRE(dev.load_preset(p));
    }
    CHECK_FALSE(dev.load_preset(99));
    REQUIRE(dev.load_preset(1));
    dev.format_param(Lim::Ceiling, dev.get_param_normalized(Lim::Ceiling), text, sizeof text);
    CHECK(std::string(text) == "-1.0 dBTP");
    REQUIRE(dev.load_preset(2));
    dev.format_param(Lim::Ceiling, dev.get_param_normalized(Lim::Ceiling), text, sizeof text);
    CHECK(std::string(text) == "-0.3 dBTP");
    dev.format_param(Lim::InputGain, dev.get_param_normalized(Lim::InputGain), text, sizeof text);
    CHECK(std::string(text) == "+6.0 dB");

    // In the catalog, as an effect with an editor; the factory makes it.
    bool listed = false;
    for (const auto& d : plugins::PluginScanner::global().descriptors()) {
        if (d.id == "baccan.limiter") {
            listed = true;
            CHECK(d.name == "Baccan Limiter");
            CHECK(d.is_effect);
            CHECK_FALSE(d.is_instrument);
        }
    }
    CHECK(listed);
    const auto made = audio::create_builtin_device("baccan.limiter");
    REQUIRE(made != nullptr);
    CHECK(std::string(made->id()) == "baccan.limiter");
    CHECK(made->has_imgui_editor());

    // Randomise never moves the Ceiling, the Input Gain, the look-ahead (the latency) or the Auto switch.
    for (std::uint32_t seed = 1; seed < 40; ++seed) {
        for (const auto& [id, value] : audio::random_params(dev, 1.0F, seed)) {
            CHECK(id != Lim::Ceiling);
            CHECK(id != Lim::InputGain);
            CHECK(id != Lim::Lookahead);
            CHECK(id != Lim::AutoRelease);
            (void)value;
        }
    }
    CHECK(audio::randomizable(dev, dev.param_info(Lim::Release)));
    CHECK(audio::randomizable(dev, dev.param_info(Lim::StereoLink)));
}

TEST_CASE("Limiter: a project with the limiter saves, loads and compensates its latency", "[limiter]") {
    audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    bus.set_change_listener([&engine](const core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());
    const std::uint32_t track = bus.model().tracks.front().track_id;
    REQUIRE(bus.load_device(track, 0, "baccan.limiter"));
    REQUIRE(bus.set_device_param(track, 0, Lim::Ceiling, Lim::ceiling_normalized(-3.0F)));
    REQUIRE(bus.set_device_param(track, 0, Lim::Lookahead, Lim::lookahead_normalized(3.0F)));
    (void)engine.graph().poll_latency_changes();
    auto* dev = engine.graph().find_strip(track)->insert(0);
    REQUIRE(dev != nullptr);
    REQUIRE(std::string(dev->id()) == "baccan.limiter");
    const std::uint32_t latency = dev->latency_samples();
    CHECK(latency == static_cast<std::uint32_t>(std::lround(0.003 * static_cast<const Lim*>(dev)->sample_rate())));
    CHECK(engine.graph().total_latency_samples() == latency);
    // a shorter look-ahead, a shorter compensation
    REQUIRE(bus.set_device_param(track, 0, Lim::Lookahead, Lim::lookahead_normalized(1.0F)));
    (void)engine.graph().poll_latency_changes();
    CHECK(engine.graph().total_latency_samples() == dev->latency_samples());
    CHECK(dev->latency_samples() < latency);
    // bypassed: no latency
    REQUIRE(bus.set_device_bypass(track, 0, true));
    (void)engine.graph().poll_latency_changes();
    CHECK(engine.graph().total_latency_samples() == 0U);
    REQUIRE(bus.set_device_bypass(track, 0, false));

    // save and load: the same device with the same settings
    const std::string text = core::project_to_json_string(bus.model());
    const auto back = core::project_from_json_string(text);
    REQUIRE(back.has_value());
    audio::AudioEngine other;
    other.sync_from_project(*back);
    auto* loaded = other.graph().find_strip(track)->insert(0);
    REQUIRE(loaded != nullptr);
    CHECK(std::string(loaded->id()) == "baccan.limiter");
    CHECK(loaded->get_param_normalized(Lim::Ceiling) == Approx(Lim::ceiling_normalized(-3.0F)));
    CHECK(loaded->get_param_normalized(Lim::Lookahead) == Approx(Lim::lookahead_normalized(1.0F)));
}

TEST_CASE("Limiter: readings report bypass, the reduction and the latency", "[limiter]") {
    constexpr double kRate = 48000.0;
    auto dev = make(kRate);
    (void)run(*dev, signal(1, kRate, 0.5, true), kRate, {512});
    dev->update_analysis();
    const auto& r = dev->analyzer().readings();
    CHECK(r.max_reduction_db < -6.0F);
    CHECK(r.max_output_true_peak_db <= -1.0F + fx::LimiterAnalyzer::kOverToleranceDb);
    CHECK(r.max_output_true_peak_db > -1.5F);
    CHECK(r.max_input_true_peak_db > 5.0F);
    CHECK(r.ceiling_db == Approx(-1.0F).margin(0.01F));
    CHECK(r.overs == 0U);
    CHECK(r.over_lamp == 0.0F);
    CHECK_FALSE(r.bypassed);
    dev->request_reset();
    dev->update_analysis();
    CHECK(dev->analyzer().readings().max_reduction_db == 0.0F);
    dev->set_bypassed(true);
    dev->update_analysis();
    CHECK(dev->analyzer().readings().bypassed);
    CHECK(dev->analyzer().readings().reduction.db == 0.0F);
}
