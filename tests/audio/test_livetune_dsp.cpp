// Baccan Live Tune (baccan.livetune): real-time pitch correction. A tone off pitch comes out on the
// nearest note of the scale (instantly at Speed 0, gradually at a slow Speed), an in-tune tone passes
// unchanged apart from the reported latency, Transpose moves it, the level is kept, unvoiced noise
// passes, silence stays silent, and every preset and range stays finite.
#include "audio/devices/device.hpp"
#include "baccan_fx/livetune.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

using baccan::fx::BaccanLiveTune;
using baccan::fx::LiveTuneRange;
using baccan::fx::LiveTuneScale;
using L = BaccanLiveTune;

namespace {

constexpr double kRate = 48000.0;
constexpr std::uint32_t kBlock = 256;
constexpr std::size_t kSecond = 48000;

double hz_of(double midi) { return 440.0 * std::exp2((midi - 69.0) / 12.0); }

/// A voice-like tone: fundamental and falling harmonics, about -15 dBFS RMS.
std::vector<float> tone(double midi, std::size_t n) {
    std::vector<float> v(n);
    const double f = hz_of(midi);
    double phase = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        double s = 0.0;
        for (int k = 1; k <= 8; ++k) {
            s += std::sin(k * phase) / k;
        }
        v[i] = static_cast<float>(0.15 * s);
        phase += 2.0 * std::numbers::pi * f / kRate;
    }
    return v;
}

std::vector<float> run(L& fx, const std::vector<float>& in) {
    std::vector<float> l = in;
    std::vector<float> r = in;
    for (std::size_t at = 0; at < in.size(); at += kBlock) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(kBlock, in.size() - at));
        baccan::audio::ProcessContext ctx{};
        ctx.in_l = l.data() + at;
        ctx.in_r = r.data() + at;
        ctx.out_l = l.data() + at;
        ctx.out_r = r.data() + at;
        ctx.nframes = n;
        ctx.sample_rate = kRate;
        fx.process(ctx);
    }
    return l;
}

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

/// The strongest frequency within +-80 cents of `near_midi`, as a MIDI number (2-cent steps).
double pitch_near(const std::vector<float>& x, std::size_t from, std::size_t to, double near_midi) {
    double best = 0.0;
    double best_midi = near_midi;
    for (double m = near_midi - 0.8; m <= near_midi + 0.8; m += 0.02) {
        const double l = level_at(x, from, to, hz_of(m));
        if (l > best) {
            best = l;
            best_midi = m;
        }
    }
    return best_midi;
}

double rms(const std::vector<float>& x, std::size_t from, std::size_t to) {
    double s = 0.0;
    for (std::size_t i = from; i < to; ++i) {
        s += static_cast<double>(x[i]) * x[i];
    }
    return std::sqrt(s / static_cast<double>(std::max<std::size_t>(1, to - from)));
}

std::unique_ptr<L> tuner(LiveTuneScale scale, int key, float speed_n, float humanize = 0.0F) {
    auto fx = std::make_unique<L>();
    fx->set_param_normalized(L::Scale, L::scale_normalized(scale));
    fx->set_param_normalized(L::Key, L::key_normalized(key));
    fx->set_param_normalized(L::Speed, speed_n);
    fx->set_param_normalized(L::Humanize, humanize);
    fx->activate(kRate, kBlock);
    return fx;
}

} // namespace

TEST_CASE("Baccan Live Tune moves an off-pitch voice onto the note", "[audio][livetune]") {
    SECTION("40 cents sharp of A3, chromatic, instant: A3") {
        auto fx = tuner(LiveTuneScale::Chromatic, 0, 0.0F);
        const std::vector<float> out = run(*fx, tone(57.4, kSecond));
        CHECK(pitch_near(out, kSecond / 2, kSecond, 57.4) == Catch::Approx(57.0).margin(0.06));
        CHECK(fx->detected_midi() == Catch::Approx(57.4F).margin(0.05F));
        CHECK(fx->target_midi() == Catch::Approx(57.0F));
    }
    SECTION("C#4 + 10 cents in C major: D4, the nearest note of the key") {
        auto fx = tuner(LiveTuneScale::Major, 0, 0.0F);
        const std::vector<float> out = run(*fx, tone(61.1, kSecond));
        CHECK(pitch_near(out, kSecond / 2, kSecond, 61.5) == Catch::Approx(62.0).margin(0.06));
    }
    SECTION("30 cents flat of E3 in A minor (a male voice range): E3") {
        auto fx = tuner(LiveTuneScale::NaturalMinor, 9, 0.0F);
        fx->set_param_normalized(L::Range, L::range_normalized(LiveTuneRange::Low));
        fx->activate(kRate, kBlock);
        const std::vector<float> out = run(*fx, tone(51.7, kSecond));
        CHECK(pitch_near(out, kSecond / 2, kSecond, 51.7) == Catch::Approx(52.0).margin(0.06));
    }
    SECTION("Amount 50 %: half way") {
        auto fx = tuner(LiveTuneScale::Chromatic, 0, 0.0F);
        fx->set_param_normalized(L::Amount, 0.5F);
        const std::vector<float> out = run(*fx, tone(57.4, kSecond));
        CHECK(pitch_near(out, kSecond / 2, kSecond, 57.3) == Catch::Approx(57.2).margin(0.06));
    }
    SECTION("Transpose +12: an octave up, on the note") {
        auto fx = tuner(LiveTuneScale::Chromatic, 0, 0.0F);
        fx->set_param_normalized(L::Transpose, L::transpose_normalized(12));
        const std::vector<float> out = run(*fx, tone(57.3, kSecond));
        CHECK(pitch_near(out, kSecond / 2, kSecond, 69.0) == Catch::Approx(69.0).margin(0.06));
        CHECK(level_at(out, kSecond / 2, kSecond, hz_of(69.0)) > 3.0 * level_at(out, kSecond / 2, kSecond, hz_of(57.3)));
    }
}

TEST_CASE("Baccan Live Tune's Speed: a slow correction takes its time", "[audio][livetune]") {
    auto fx = tuner(LiveTuneScale::Chromatic, 0, 1.0F); // 400 ms
    const std::vector<float> out = run(*fx, tone(57.45, 3 * kSecond));
    const std::size_t lat = fx->latency_samples();
    // Early on the voice is still close to where it was sung; seconds later it is on the note.
    const double early = pitch_near(out, lat + 2400, lat + 7200, 57.3);
    const double late = pitch_near(out, 2 * kSecond, 3 * kSecond, 57.3);
    INFO("early " << early << ", late " << late);
    CHECK(early > 57.25);
    CHECK(late == Catch::Approx(57.0).margin(0.06));
}

TEST_CASE("Baccan Live Tune keeps an in-tune voice, its level, noise and silence", "[audio][livetune]") {
    auto fx = tuner(LiveTuneScale::Chromatic, 0, 0.0F);
    const std::vector<float> in = tone(57.0, kSecond);
    const std::vector<float> out = run(*fx, in);
    const std::size_t lat = fx->latency_samples();
    CHECK(lat == L::delay_for(LiveTuneRange::Mid, kRate));
    CHECK(lat < 1024U); // about 20 ms in the Mid range
    // On the note: the output is the input, delayed, nearly sample for sample.
    double num = 0.0;
    double den_a = 0.0;
    double den_b = 0.0;
    for (std::size_t i = kSecond / 2; i < kSecond; ++i) {
        num += static_cast<double>(out[i]) * in[i - lat];
        den_a += static_cast<double>(out[i]) * out[i];
        den_b += static_cast<double>(in[i - lat]) * in[i - lat];
    }
    CHECK(num / std::sqrt(den_a * den_b) > 0.98);

    // Shifted down three semitones the level stays within 2 dB (PSOLA spreads the periods apart).
    auto shifter = tuner(LiveTuneScale::Chromatic, 0, 0.0F);
    shifter->set_param_normalized(L::Transpose, L::transpose_normalized(-3));
    const std::vector<float> moved = run(*shifter, in);
    const double ratio_db = 20.0 * std::log10(rms(moved, kSecond / 2, kSecond) / rms(in, kSecond / 2, kSecond));
    INFO("level change " << ratio_db << " dB");
    CHECK(std::fabs(ratio_db) < 2.0);

    // Noise (a breath, an "s") passes at its level; silence stays silent.
    std::vector<float> noise(kSecond / 2);
    std::uint32_t r = 7U;
    for (float& x : noise) {
        r = r * 1664525U + 1013904223U;
        x = 0.1F * (static_cast<float>(r >> 8U) / 8388608.0F - 1.0F);
    }
    auto breath = tuner(LiveTuneScale::Major, 0, 0.0F);
    const std::vector<float> nout = run(*breath, noise);
    const double noise_db = 20.0 * std::log10(rms(nout, 4800, noise.size()) / rms(noise, 4800, noise.size()));
    INFO("noise level change " << noise_db << " dB");
    CHECK(std::fabs(noise_db) < 1.5);
    auto quiet = tuner(LiveTuneScale::Major, 0, 0.0F);
    const std::vector<float> sout = run(*quiet, std::vector<float>(kSecond / 4, 0.0F));
    CHECK(rms(sout, 0, sout.size()) == 0.0);
}

TEST_CASE("Baccan Live Tune: presets, ranges, sample rates and parameter text", "[audio][livetune]") {
    L probe;
    for (std::uint32_t p = 0; p < probe.preset_count(); ++p) {
        for (const LiveTuneRange range : {LiveTuneRange::Bass, LiveTuneRange::High}) {
            auto fx = std::make_unique<L>();
            REQUIRE(fx->load_preset(p));
            fx->set_param_normalized(L::Range, L::range_normalized(range));
            fx->activate(kRate, kBlock);
            const std::vector<float> out = run(*fx, tone(range == LiveTuneRange::Bass ? 40.3 : 72.3, kSecond / 2));
            INFO(fx->preset_name(p) << " / " << L::range_name(range));
            float peak = 0.0F;
            for (const float x : out) {
                REQUIRE(std::isfinite(x));
                peak = std::max(peak, std::fabs(x));
            }
            CHECK(peak < 1.0F);
            CHECK(rms(out, kSecond / 4, out.size()) > 0.02);
        }
    }
    CHECK(L::delay_for(LiveTuneRange::Bass, 48000.0) > L::delay_for(LiveTuneRange::High, 48000.0));
    CHECK(L::delay_for(LiveTuneRange::Mid, 96000.0) == Catch::Approx(2 * L::delay_for(LiveTuneRange::Mid, 48000.0)).margin(70));
    CHECK(L::nearest_note(61.1, 0, LiveTuneScale::Major) == 62);
    CHECK(L::nearest_note(61.0, 0, LiveTuneScale::Major) == 60); // a tie goes down
    CHECK(L::nearest_note(63.4, 9, LiveTuneScale::MinorPentatonic) == 64);
    char buf[64];
    probe.format_param(L::Speed, 0.0F, buf, sizeof buf);
    CHECK(std::string(buf) == "Instant (robot)");
    probe.format_param(L::Key, L::key_normalized(10), buf, sizeof buf);
    CHECK(std::string(buf) == "Bb");
    probe.format_param(L::Scale, L::scale_normalized(LiveTuneScale::Blues), buf, sizeof buf);
    CHECK(std::string(buf) == "Blues");
    probe.format_param(L::Range, L::range_normalized(LiveTuneRange::Low), buf, sizeof buf);
    CHECK(std::string(buf) == "Low (80-700 Hz)");
    probe.format_param(L::Transpose, L::transpose_normalized(-5), buf, sizeof buf);
    CHECK(std::string(buf) == "-5 st");

    // At 96 kHz it still finds the note.
    auto hi = std::make_unique<L>();
    hi->set_param_normalized(L::Speed, 0.0F);
    hi->activate(96000.0, kBlock);
    std::vector<float> in(96000);
    double phase = 0.0;
    for (float& x : in) {
        x = static_cast<float>(0.2 * std::sin(phase) + 0.1 * std::sin(2.0 * phase));
        phase += 2.0 * std::numbers::pi * hz_of(64.35) / 96000.0;
    }
    std::vector<float> l = in;
    std::vector<float> r = in;
    for (std::size_t at = 0; at < in.size(); at += kBlock) {
        baccan::audio::ProcessContext ctx{};
        ctx.in_l = l.data() + at;
        ctx.in_r = r.data() + at;
        ctx.out_l = l.data() + at;
        ctx.out_r = r.data() + at;
        ctx.nframes = kBlock;
        ctx.sample_rate = 96000.0;
        hi->process(ctx);
    }
    CHECK(hi->detected_midi() == Catch::Approx(64.35F).margin(0.05F));
    CHECK(hi->target_midi() == Catch::Approx(64.0F));
}
