// M25 stage 1: tempo map and signature changes (D-017).
#include "core/tempo_map.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>

using baccan::core::SignaturePoint;
using baccan::core::TempoMap;
using baccan::core::TempoPoint;
using Catch::Approx;

TEST_CASE("TempoMap: constant tempo matches beats * 60 / bpm", "[core][m25][tempo]") {
    const TempoMap m(120.0);
    CHECK(m.seconds_at(0.0) == Approx(0.0));
    CHECK(m.seconds_at(4.0) == Approx(2.0));
    CHECK(m.beat_at_seconds(2.0) == Approx(4.0));
    CHECK(m.bpm_at(100.0) == Approx(120.0));
    CHECK(m.samples_at(1.0, 48000.0) == 24000U);
    CHECK(m.beat_at_samples(24000, 48000.0) == Approx(1.0));
    CHECK(m.is_constant());
}

TEST_CASE("TempoMap: tempo steps", "[core][m25][tempo]") {
    // 120 BPM for 4 beats (2 s), then 60 BPM
    const TempoMap m(120.0, {{4.0, 60.0, false}}, 4, 4, {});
    CHECK(m.bpm_at(3.9) == Approx(120.0));
    CHECK(m.bpm_at(4.0) == Approx(60.0));
    CHECK(m.seconds_at(4.0) == Approx(2.0));
    CHECK(m.seconds_at(6.0) == Approx(4.0)); // 2 beats at 60 BPM = 2 s
    CHECK(m.beat_at_seconds(4.0) == Approx(6.0));
    CHECK(m.beat_at_seconds(1.0) == Approx(2.0));
    CHECK(m.seconds_between(2.0, 6.0) == Approx(1.0 + 2.0));
}

TEST_CASE("TempoMap: linear ramps integrate exactly", "[core][m25][tempo]") {
    // ramp from 60 to 120 BPM over 4 beats: bpm(b) = 60 + 15 b
    const TempoMap m(60.0, {{0.0001, 60.0, true}, {4.0, 120.0, false}}, 4, 4, {});
    // reference: numeric integration of 60 / bpm(b)
    const auto reference = [](double beat) {
        const int n = 200000;
        double s = 0.0;
        for (int i = 0; i < n; ++i) {
            const double b = (static_cast<double>(i) + 0.5) / n * beat;
            s += 60.0 / (60.0 + 15.0 * b) * (beat / n);
        }
        return s;
    };
    CHECK(m.seconds_at(2.0) == Approx(reference(2.0)).epsilon(1e-4));
    CHECK(m.seconds_at(4.0) == Approx(reference(4.0)).epsilon(1e-4));
    CHECK(m.bpm_at(2.0) == Approx(90.0).epsilon(1e-3));
    CHECK(m.bpm_at(5.0) == Approx(120.0));
}

TEST_CASE("TempoMap: round trips are stable and conversions monotonic", "[core][m25][tempo]") {
    const TempoMap m(100.0, {{3.0, 140.0, true}, {7.0, 80.0, false}, {12.0, 200.0, true}, {20.0, 90.0, false}}, 4, 4, {});
    double prev = -1.0;
    for (double b = 0.0; b < 40.0; b += 0.137) {
        const double s = m.seconds_at(b);
        CHECK(s > prev);
        prev = s;
        CHECK(m.beat_at_seconds(s) == Approx(b).margin(1e-9));
    }
    // sample round trip within half a sample
    for (std::uint64_t smp = 0; smp < 3'000'000; smp += 12345) {
        const double beat = m.beat_at_samples(smp, 48000.0);
        const auto back = m.samples_at(beat, 48000.0);
        CHECK(std::llabs(static_cast<long long>(back) - static_cast<long long>(smp)) <= 1);
    }
    // sequential lookup agrees with the binary one
    std::size_t hint = 0;
    for (double s = 0.0; s < 60.0; s += 0.0021) {
        CHECK(m.beat_at_seconds(s, hint) == Approx(m.beat_at_seconds(s)).margin(1e-12));
    }
}

TEST_CASE("TempoMap: points are sanitised", "[core][m25][tempo]") {
    const TempoMap m(120.0, {{8.0, 5000.0, false}, {-1.0, 90.0, false}, {4.0, 10.0, false}, {4.0, 80.0, false}}, 4, 4, {});
    REQUIRE(m.tempo_points().size() == 2);          // negative beat dropped, duplicate beat merged
    CHECK(m.tempo_points()[0].bpm == Approx(80.0)); // the last point at a beat wins
    CHECK(m.tempo_points()[1].bpm == Approx(999.0)); // clamped
    CHECK(TempoMap(5.0).base_bpm() == Approx(20.0));
}

TEST_CASE("TempoMap: bars follow signature changes (beat = quarter note)", "[core][m25][tempo]") {
    // 4/4 for 2 bars (8 beats), then 3/4 for 2 bars (6 beats), then 6/8 (3 beats per bar)
    const TempoMap m(120.0, {}, 4, 4, {{8.0, 3, 4}, {14.0, 6, 8}});
    auto p = m.bar_at(0.0);
    CHECK(p.bar == 1);
    CHECK(p.beats_per_bar == Approx(4.0));
    p = m.bar_at(7.5);
    CHECK(p.bar == 2);
    CHECK(p.beat_in_bar == Approx(3.5));
    p = m.bar_at(8.0);
    CHECK(p.bar == 3);
    CHECK(p.beats_per_bar == Approx(3.0));
    CHECK(p.num == 3);
    p = m.bar_at(13.9);
    CHECK(p.bar == 4);
    p = m.bar_at(14.0);
    CHECK(p.bar == 5);
    CHECK(p.beats_per_bar == Approx(3.0)); // 6/8 = 3 quarter notes
    CHECK(p.den == 8);
    p = m.bar_at(17.0);
    CHECK(p.bar == 6);
    CHECK(m.beat_of_bar(1) == Approx(0.0));
    CHECK(m.beat_of_bar(3) == Approx(8.0));
    CHECK(m.beat_of_bar(5) == Approx(14.0));
    CHECK(m.beat_of_bar(6) == Approx(17.0));
    CHECK(m.bar_start_at(15.5) == Approx(14.0));
    CHECK(TempoMap(120.0, {}, 7, 8, {}).beats_per_bar_at(0.0) == Approx(3.5));

    // a signature change in the middle of a bar snaps to that bar's start
    const TempoMap snapped(120.0, {}, 4, 4, {{6.0, 3, 4}});
    REQUIRE(snapped.signature_points().size() == 1);
    CHECK(snapped.signature_points()[0].beat == Approx(4.0));
}

TEST_CASE("TempoMap: base_beats_between counts source beats at the base tempo", "[core][m25][tempo]") {
    const TempoMap constant(120.0);
    CHECK(constant.base_beats_between(2.0, 6.0) == Approx(4.0));
    const TempoMap m(120.0, {{4.0, 60.0, false}}, 4, 4, {});
    // [2, 6]: 2 beats at 120 (1 s) + 2 beats at 60 (2 s) = 3 s = 6 beats at the 120 BPM base
    CHECK(m.base_beats_between(2.0, 6.0) == Approx(6.0));
}
