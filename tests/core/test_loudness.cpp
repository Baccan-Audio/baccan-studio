// M24 stage 5: BS.1770-4 / EBU R 128 loudness, checked against synthetic EBU Tech 3341 / 3342
// style signals (the reference tolerances are +-0.1 LU for loudness, +-1 LU for range, and
// +-0.4 dB for true peak).
#include "core/loudness.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <numbers>
#include <vector>

using baccan::core::LoudnessMeter;
using Catch::Approx;

namespace {

constexpr double kRate = 48000.0;

double dbfs(double db) { return std::pow(10.0, db / 20.0); }

/// Appends `seconds` of a stereo sine (`freq` Hz, peak `level_db` dBFS, both channels) to `l`/`r`.
void tone(std::vector<float>& l, std::vector<float>& r, double seconds, double level_db,
          double freq = 1000.0, double phase = 0.0) {
    const std::size_t n = static_cast<std::size_t>(seconds * kRate);
    const std::size_t base = l.size();
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(base + i) / kRate;
        const auto s = static_cast<float>(dbfs(level_db) * std::sin(2.0 * std::numbers::pi * freq * t + phase));
        l.push_back(s);
        r.push_back(s);
    }
}

LoudnessMeter measure(const std::vector<float>& l, const std::vector<float>& r, std::size_t block = 480) {
    LoudnessMeter m(kRate);
    for (std::size_t i = 0; i < l.size(); i += block) { // block size must not matter
        m.process(l.data() + i, r.data() + i, std::min(block, l.size() - i));
    }
    return m;
}

} // namespace

TEST_CASE("Loudness: Tech 3341 case 1/2 - stereo 1 kHz sine at -23 / -33 dBFS", "[core][m24][loudness]") {
    for (const double level : {-23.0, -33.0}) {
        std::vector<float> l, r;
        tone(l, r, 20.0, level);
        const auto m = measure(l, r);
        CHECK(m.momentary() == Approx(level).margin(0.1));
        CHECK(m.short_term() == Approx(level).margin(0.1));
        CHECK(m.integrated() == Approx(level).margin(0.1));
    }
}

TEST_CASE("Loudness: the block size of the feed does not change the result", "[core][m24][loudness]") {
    std::vector<float> l, r;
    tone(l, r, 12.0, -20.0, 440.0);
    const double a = measure(l, r, 1).integrated();
    const double b = measure(l, r, 4096).integrated();
    const double c = measure(l, r, 480).integrated();
    CHECK(a == Approx(b).margin(1e-9));
    CHECK(a == Approx(c).margin(1e-9));
}

TEST_CASE("Loudness: gating - quiet passages do not count", "[core][m24][loudness]") {
    // 10 s at -45, 20 s at -23, 10 s at -45 LUFS: the mean of everything is -25.9 LUFS, so the
    // relative gate sits at -35.9 and removes the quiet parts: -23.0.
    std::vector<float> l, r;
    tone(l, r, 10.0, -45.0);
    tone(l, r, 20.0, -23.0);
    tone(l, r, 10.0, -45.0);
    CHECK(measure(l, r).integrated() == Approx(-23.0).margin(0.1));

    // Quiet passages only 10 LU below stay in when they are above the relative gate (-35.7 here):
    // the integrated value is then the mean energy of everything.
    std::vector<float> lq, rq;
    tone(lq, rq, 10.0, -33.0);
    tone(lq, rq, 20.0, -23.0);
    tone(lq, rq, 10.0, -33.0);
    const double z = (20.0 * std::pow(10.0, (-23.0 + 0.691) / 10.0) +
                      20.0 * std::pow(10.0, (-33.0 + 0.691) / 10.0)) / 40.0;
    CHECK(measure(lq, rq).integrated() == Approx(-0.691 + 10.0 * std::log10(z)).margin(0.15));

    // Below the absolute gate (-70 LUFS) nothing counts at all: 20 s at -80 then 20 s at -30.
    std::vector<float> l2, r2;
    tone(l2, r2, 20.0, -80.0);
    tone(l2, r2, 20.0, -30.0);
    CHECK(measure(l2, r2).integrated() == Approx(-30.0).margin(0.1));

    // Silence measures nothing.
    std::vector<float> l3(48000 * 5, 0.0F), r3(48000 * 5, 0.0F);
    CHECK(std::isinf(measure(l3, r3).integrated()));
    CHECK(std::isinf(measure(l3, r3).momentary()));
}

TEST_CASE("Loudness: K-weighting follows the BS.1770-4 curve", "[core][m24][loudness]") {
    const auto level = [](double freq) {
        std::vector<float> l, r;
        tone(l, r, 6.0, -20.0, freq);
        return measure(l, r).short_term();
    };
    // Reference: the published 48 kHz coefficients of BS.1770-4 (pre-filter + RLB) give, relative
    // to 1 kHz (+0.698 dB), -1.831 dB at 100 Hz and +3.344 dB at 10 kHz.
    CHECK(level(1000.0) == Approx(-20.0).margin(0.1));
    CHECK(level(100.0) - level(1000.0) == Approx(-1.831).margin(0.05));
    CHECK(level(10000.0) - level(1000.0) == Approx(3.344).margin(0.05));
}

TEST_CASE("Loudness: one channel only is 3 dB lower than the same signal on both",
          "[core][m24][loudness]") {
    std::vector<float> l, r;
    tone(l, r, 6.0, -20.0);
    std::fill(r.begin(), r.end(), 0.0F);
    CHECK(measure(l, r).short_term() == Approx(-23.0).margin(0.1)); // -20 - 3.01 dB
}

TEST_CASE("Loudness range (Tech 3342 case 1 shape): 20 s at -20 then 20 s at -30 LUFS = 10 LU",
          "[core][m24][loudness]") {
    std::vector<float> l, r;
    tone(l, r, 20.0, -20.0);
    tone(l, r, 20.0, -30.0);
    CHECK(measure(l, r).loudness_range() == Approx(10.0).margin(1.0));

    std::vector<float> l2, r2;
    tone(l2, r2, 30.0, -25.0); // a steady programme has no range
    CHECK(measure(l2, r2).loudness_range() == Approx(0.0).margin(0.2));
}

TEST_CASE("True peak: a fs/4 sine at 45 degrees hides 3 dB between the samples (Tech 3341 case 15-19 shape)",
          "[core][m24][loudness]") {
    std::vector<float> l, r;
    tone(l, r, 2.0, -6.0, kRate / 4.0, std::numbers::pi / 4.0);
    const auto m = measure(l, r);
    CHECK(m.sample_peak_db() == Approx(-9.0).margin(0.1)); // samples only reach 0.707 of the peak
    CHECK(m.true_peak_db() == Approx(-6.0).margin(0.4));   // the reconstructed wave reaches -6 dBTP
    CHECK(m.true_peak_db() >= m.sample_peak_db());

    // A sine that is sampled on its peaks reads the same on both.
    std::vector<float> l2, r2;
    tone(l2, r2, 2.0, -3.0, kRate / 4.0, std::numbers::pi / 2.0);
    const auto m2 = measure(l2, r2);
    CHECK(m2.sample_peak_db() == Approx(-3.0).margin(0.1));
    CHECK(m2.true_peak_db() == Approx(-3.0).margin(0.4));
}

TEST_CASE("Loudness: other sample rates give the same readings", "[core][m24][loudness]") {
    const double rate = 44100.0;
    LoudnessMeter m(rate);
    std::vector<float> s(static_cast<std::size_t>(rate * 10));
    for (std::size_t i = 0; i < s.size(); ++i) {
        s[i] = static_cast<float>(dbfs(-23.0) * std::sin(2.0 * std::numbers::pi * 1000.0 * static_cast<double>(i) / rate));
    }
    m.process(s.data(), s.data(), s.size());
    CHECK(m.integrated() == Approx(-23.0).margin(0.1));
}
